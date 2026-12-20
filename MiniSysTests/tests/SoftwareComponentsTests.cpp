// v2.31: the parsers behind the runtime-component collectors, the fallback
// install date and the components' uninstall plans. Pure: every manifest here
// is made up, nothing on this machine is read (the one test that collects is
// skipped unless MINISYS_TESTS_REAL_SCAN=1).
#include <gtest/gtest.h>

#include "core/SoftwareComponents.h"
#include "core/SoftwareInventory.h"
#include "core/SoftwareUninstall.h"

#include "util/Json.h"
#include "util/StringUtils.h"

#include <windows.h>

#include <atomic>
#include <map>

namespace fs = std::filesystem;

namespace minisys {
namespace {

using SoftwareUninstall::BuildPlan;
using SoftwareUninstall::Env;
using SoftwareUninstall::Judge;
using SoftwareUninstall::LaunchResult;
using SoftwareUninstall::LaunchSpec;
using SoftwareUninstall::MakePlatform;
using SoftwareUninstall::MakeTarget;
using SoftwareUninstall::Method;
using SoftwareUninstall::Outcome;
using SoftwareUninstall::Plan;
using SoftwareUninstall::Platform;
using SoftwareUninstall::RunState;
using SoftwareUninstall::Summary;
using SoftwareUninstall::Target;
using SoftwareUninstall::Verdict;
using SoftwareInventory::InventoryPageJson;
using SoftwareInventory::SnapshotFromJson;
using SoftwareInventory::SnapshotToJson;

std::wstring W(const wchar_t* s) { return s; }

std::wstring EnvValue(const wchar_t* name) {
    const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (n == 0) return {};
    std::wstring v(n, L'\0');
    GetEnvironmentVariableW(name, v.data(), n);
    v.resize(n - 1);
    return v;
}

Json Parse(const wchar_t* text) {
    Json j;
    std::wstring err;
    if (!Json::Parse(text, j, err)) ADD_FAILURE() << "test JSON does not parse: " << WideToUtf8(err);
    return j;
}

std::string LocalDayOfUnix(long long seconds) {
    // An independent conversion: Unix seconds → FILETIME → local time.
    ULARGE_INTEGER ul{};
    ul.QuadPart = static_cast<unsigned long long>(seconds + 11644473600LL) * 10000000ULL;
    FILETIME ft{ ul.LowPart, ul.HighPart }, local{};
    SYSTEMTIME st{};
    FileTimeToLocalFileTime(&ft, &local);
    FileTimeToSystemTime(&local, &st);
    char buf[16] = {};
    sprintf_s(buf, "%04u-%02u-%02u", st.wYear, st.wMonth, st.wDay);
    return buf;
}

std::wstring Narrow(const std::string& s) { return std::wstring(s.begin(), s.end()); }

SoftwareEntry Component(SoftwareSource src, const wchar_t* name) {
    SoftwareEntry e;
    e.name = name;
    e.matchKey = ToLower(name);
    e.sources = { src };
    return e;
}

// Puts an environment variable back the way it was when the scope ends.
struct ScopedEnv {
    ScopedEnv(const wchar_t* name, const std::wstring& value) : name_(name), was_(EnvValue(name)) {
        SetEnvironmentVariableW(name, value.c_str());
    }
    ~ScopedEnv() { SetEnvironmentVariableW(name_, was_.empty() ? nullptr : was_.c_str()); }
    const wchar_t* name_;
    std::wstring was_;
};

// A disk that only knows what the test put on it (same shape as in the
// uninstall tests), and a PATH that holds exactly the commands named.
struct FakeDisk {
    std::map<std::wstring, std::wstring> files;
    std::map<std::wstring, std::wstring> path;   // command name → full path

    void add(const wchar_t* path) { files[ToLower(path)] = path; }
    void onPath(const wchar_t* name, const wchar_t* full) { path[ToLower(name)] = full; }
    Env env() const {
        Env e;
        e.resolve = [this](const std::wstring& candidate, std::wstring& full) {
            const auto it = files.find(ToLower(candidate));
            if (it == files.end()) return false;
            full = it->second;
            return true;
        };
        e.elevated = [] { return false; };
        e.onPath = [this](const std::wstring& name, std::wstring& full) {
            const auto it = path.find(ToLower(name));
            if (it == path.end()) return false;
            full = it->second;
            return true;
        };
        return e;
    }
};

fs::path TempDir(const wchar_t* tag) {
    const fs::path dir = fs::temp_directory_path() / (std::wstring(tag) + std::to_wstring(::GetTickCount64()));
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir;
}

// ---- VS Code ------------------------------------------------------------------------

TEST(SoftwareComponents, VscodeManifestGivesOneEntryPerExtension) {
    const Json manifest = Parse(LR"([
      { "identifier": { "id": "ms-python.python" }, "version": "2026.14.0",
        "relativeLocation": "ms-python.python-2026.14.0",
        "metadata": { "installedTimestamp": 1767256800000, "publisherDisplayName": "Microsoft" } },
      { "identifier": { "id": "ms-ceintl.vscode-language-pack-zh-hans" }, "version": "1.100.0",
        "relativeLocation": "ms-ceintl.vscode-language-pack-zh-hans-1.100.0",
        "metadata": { "installedTimestamp": 1767256800000, "isApplicationScoped": true } },
      { "identifier": { "id": "pub.localized" }, "version": "2.0.0",
        "relativeLocation": "pub.localized-2.0.0",
        "metadata": { "installedTimestamp": 1767256800000 } },
      { "identifier": { "id": "pub.no-messages" }, "version": "2.0.1",
        "relativeLocation": "pub.no-messages-2.0.1", "metadata": {} },
      { "identifier": { "id": "no.folder" }, "version": "0.0.1", "metadata": {} }
    ])");
    int reads = 0;
    const auto reader = [&reads](const fs::path& dir, const wchar_t* file, Json& pkg) {
        ++reads;
        const std::wstring id = dir.filename().wstring();
        if (id.rfind(L"pub.", 0) != 0) {
            if (id.rfind(L"ms-python", 0) != 0) return false;   // the language pack has no package.json
            pkg = Parse(LR"({ "displayName": "Python", "description": "Python language support",
                              "publisher": "ms-python",
                              "repository": { "type": "git", "url": "https://github.com/microsoft/vscode-python" } })");
            return true;
        }
        // Two extensions whose texts are message keys; the second has no messages file.
        pkg = Parse(LR"({ "displayName": "%displayName%", "description": "%description%" })");
        if (id.rfind(L"pub.localized", 0) != 0) return std::wcscmp(file, L"package.json") == 0;
        if (std::wcscmp(file, L"package.json") == 0) return true;
        pkg = Parse(LR"({ "displayName": "Localized Name", "description": { "message": "Says hello" } })");
        return true;
    };
    const fs::path extDir = LR"(C:\Users\u\.vscode\extensions)";
    const auto es = SoftwareComponents::FromVscodeManifest(manifest, extDir, reader);

    ASSERT_EQ(es.size(), 5u);
    EXPECT_EQ(reads, 6) << "package.json of the four with a folder, plus package.nls.json of the two that need it";

    const SoftwareEntry& py = es[0];
    EXPECT_EQ(py.name, L"Python") << "the display name is what people know it by";
    EXPECT_EQ(py.description, L"ms-python.python — Python language support") << "the id stays in the text";
    EXPECT_EQ(py.matchKey, L"ms-python.python");
    EXPECT_EQ(py.uninstall.componentId, L"ms-python.python");
    EXPECT_EQ(py.version, L"2026.14.0");
    EXPECT_EQ(py.publisher, L"Microsoft");
    EXPECT_EQ(py.installLocation, (extDir / L"ms-python.python-2026.14.0").wstring());
    EXPECT_EQ(py.uninstall.verifyPath, py.installLocation) << "gone when the folder is";
    EXPECT_EQ(py.urlInfo, L"https://github.com/microsoft/vscode-python");
    EXPECT_EQ(py.sources, std::vector<SoftwareSource>{ SoftwareSource::VscodeExt });
    EXPECT_EQ(py.category, W(SoftwareInventory::kCatVscodeExt));
    EXPECT_EQ(py.installDateSource, InstallDateSource::Package);
    EXPECT_EQ(py.installDate, Narrow(LocalDayOfUnix(1767256800)));
    EXPECT_FALSE(py.isHidden);

    EXPECT_TRUE(es[1].isHidden) << "a language pack belongs to the application";
    EXPECT_EQ(es[1].name, L"ms-ceintl.vscode-language-pack-zh-hans") << "no package.json: the id is the name";
    EXPECT_TRUE(es[4].installLocation.empty()) << "no folder, nothing to point at or verify";
    EXPECT_TRUE(es[4].installDate.empty());
    EXPECT_EQ(es[4].installDateSource, InstallDateSource::None);

    // "%displayName%" is a key into package.nls.json, as VS Code resolves it.
    EXPECT_EQ(es[2].name, L"Localized Name");
    EXPECT_EQ(es[2].description, L"pub.localized — Says hello");
    EXPECT_EQ(es[2].uninstall.componentId, L"pub.localized") << "the id is still what the command takes";
    // No messages file: the key says nothing, so the id is the name and the
    // unresolved description is dropped rather than shown as "%description%".
    EXPECT_EQ(es[3].name, L"pub.no-messages");
    EXPECT_TRUE(es[3].description.empty());
}

// ---- VS Code's message keys and Chromium's text numbers ----------------------------

TEST(SoftwareComponents, ManifestTextsAndNumbersComeInTwoSpellings) {
    const Json nls = Parse(LR"({ "displayName": "From NLS", "plain": "a text",
        "obj": { "message": "from an object", "comment": ["for translators"] } })");
    EXPECT_EQ(SoftwareComponents::ManifestText(nls, L"plain", nls), L"a text") << "not a key: as it is";
    EXPECT_EQ(SoftwareComponents::ManifestText(Parse(LR"({ "displayName": "%displayName%" })"), L"displayName", nls),
              L"From NLS");
    EXPECT_EQ(SoftwareComponents::ManifestText(Parse(LR"({ "description": "%obj%" })"), L"description", nls),
              L"from an object");
    EXPECT_EQ(SoftwareComponents::ManifestText(Parse(LR"({ "description": "%missing%" })"), L"description", nls),
              L"%missing%") << "nothing found leaves the text alone";
    EXPECT_TRUE(SoftwareComponents::ManifestText(nls, L"absent", nls).empty());

    EXPECT_EQ(SoftwareComponents::NumberValue(Json(1767256800000.0)), 1767256800000LL);
    EXPECT_EQ(SoftwareComponents::NumberValue(Json(std::wstring(L"13441004995877974"))), 13441004995877974LL)
        << "Chromium writes 64-bit values as strings";
    EXPECT_EQ(SoftwareComponents::NumberValue(Json(std::wstring(L"-7"))), -7LL);
    EXPECT_EQ(SoftwareComponents::NumberValue(Json(std::wstring(L"12abc"))), 0LL);
    EXPECT_EQ(SoftwareComponents::NumberValue(Json(true)), 0LL);
}

// ---- RECORD -------------------------------------------------------------------------

TEST(SoftwareComponents, RecordSumsTheSizeColumnAndFindsThePackageFolder) {
    const SoftwareComponents::RecordInfo r = SoftwareComponents::ReadRecord(
        L"PyYAML/__init__.py,sha256=abc,1234\r\n"
        L"PyYAML/parser.py,sha256=def,\"5678\"\r\n"
        L"\"PyYAML/a, b.py\",,90\r\n"
        L"..\\..\\Scripts\\yaml-cli.exe,sha256=zz,1000\r\n"
        L"PyYAML-6.0.3.dist-info/METADATA,,2000\r\n"
        L"PyYAML-6.0.3.dist-info/RECORD,,\r\n");
    EXPECT_EQ(r.bytes, 10002u) << "every file's size, the metadata and the script outside site-packages included";
    EXPECT_TRUE(r.hasSizes);
    EXPECT_EQ(r.where, L"PyYAML/") << "the folder every file in site-packages shares";

    // One module file is the whole package.
    const auto six = SoftwareComponents::ReadRecord(L"six.py,,30000\nsix-1.17.0.dist-info/METADATA,,100\n");
    EXPECT_EQ(six.where, L"six.py");
    EXPECT_EQ(six.bytes, 30100u);

    // A folder other packages share: the sum is still this package's own.
    const auto cudnn = SoftwareComponents::ReadRecord(
        L"nvidia/cudnn/bin/x.dll,,10\nnvidia/cudnn/include/y.h,,20\n"
        L"nvidia_cudnn_cu12-9.10.0.dist-info/METADATA,,30\n");
    EXPECT_EQ(cudnn.where, L"nvidia/cudnn/");
    EXPECT_EQ(cudnn.bytes, 60u);
    const auto spread = SoftwareComponents::ReadRecord(L"nvidia/cublas/bin/a.dll,,1\nnvidia/cudnn/bin/b.dll,,2\n");
    EXPECT_EQ(spread.where, L"nvidia/");

    // Files in more than one place: the package is where most of it is. The
    // compiled copy of a top-level module lies in a __pycache__ everyone shares.
    const auto numpy = SoftwareComponents::ReadRecord(
        L"numpy/__init__.py,,100\nnumpy.libs/x.dll,,5\n__pycache__/f2py.cpython-313.pyc,,50\n");
    EXPECT_EQ(numpy.where, L"numpy/");
    EXPECT_EQ(numpy.bytes, 155u) << "the .pyc counts, where it lies";
    const auto wide = SoftwareComponents::ReadRecord(L"a/__init__.py,,30\nb/__init__.py,,2\nsix.py,,3\n");
    EXPECT_EQ(wide.where, L"a/");
    const auto single = SoftwareComponents::ReadRecord(L"a/__init__.py,,1\nsix.py,,3\n");
    EXPECT_EQ(single.where, L"six.py");

    // Nothing inside site-packages, or a record without sizes.
    const auto scripts = SoftwareComponents::ReadRecord(L"..\\..\\Scripts\\tool.exe,,40\n");
    EXPECT_TRUE(scripts.where.empty());
    EXPECT_EQ(scripts.bytes, 40u);
    const auto none = SoftwareComponents::ReadRecord(L"pkg/__init__.py,sha256=abc,\n");
    EXPECT_FALSE(none.hasSizes);
    EXPECT_EQ(none.bytes, 0u);
    EXPECT_EQ(none.where, L"pkg/");
}

// ---- Node packages ------------------------------------------------------------------

TEST(SoftwareComponents, NodePackagesComeFromEachManagersGlobalFolder) {
    const Json pkg = Parse(LR"({ "name": "playwright", "version": "1.61.1",
        "description": "A framework for web testing", "author": { "name": "Microsoft" },
        "homepage": "https://playwright.dev", "bin": { "playwright": "cli.js", "pw": "cli.js" } })");
    const SoftwareEntry e = SoftwareComponents::FromNodePackage(
        pkg, LR"(C:\Users\u\AppData\Roaming\npm\node_modules\playwright)", SoftwareSource::NpmGlobal);
    EXPECT_EQ(e.name, L"playwright");
    EXPECT_EQ(e.matchKey, L"playwright");
    EXPECT_EQ(e.version, L"1.61.1");
    EXPECT_EQ(e.publisher, L"Microsoft") << "an author may be an object";
    EXPECT_EQ(e.description, L"A framework for web testing\n命令行工具: playwright, pw");
    EXPECT_EQ(e.urlInfo, L"https://playwright.dev");
    EXPECT_EQ(e.sources, std::vector<SoftwareSource>{ SoftwareSource::NpmGlobal });
    EXPECT_EQ(e.category, W(SoftwareInventory::kCatNodePkg));
    EXPECT_EQ(e.uninstall.verifyPath, LR"(C:\Users\u\AppData\Roaming\npm\node_modules\playwright)");

    // A scoped folder whose package.json lost its name: "@scope/name".
    const Json noName = Parse(LR"({ "version": "0.1.0" })");
    const SoftwareEntry scoped = SoftwareComponents::FromNodePackage(
        noName, LR"(C:\npm\node_modules\@mermaid-js\mermaid-cli)", SoftwareSource::NpmGlobal);
    EXPECT_EQ(scoped.name, L"@mermaid-js/mermaid-cli");
    EXPECT_TRUE(scoped.publisher.empty());
    EXPECT_TRUE(scoped.description.empty());

    // The folder's creation day is the date, taken from a real folder.
    const fs::path dir = TempDir(L"minisys-comp-");
    const SoftwareEntry made = SoftwareComponents::FromNodePackage(noName, dir, SoftwareSource::BunGlobal);
    EXPECT_EQ(made.name, dir.filename().wstring());
    EXPECT_EQ(made.installDateSource, InstallDateSource::FolderCreated);
    EXPECT_EQ(made.installDate, SoftwareComponents::FolderCreatedDay(dir));
    std::error_code ec;
    fs::remove(dir, ec);
}

// ---- Python -------------------------------------------------------------------------

TEST(SoftwareComponents, DistInfoNamesSplitAtTheFirstDigit) {
    std::wstring n, v;
    ASSERT_TRUE(SoftwareComponents::ParseDistInfoDir(L"absl_py-2.4.0.dist-info", n, v));
    EXPECT_EQ(n, L"absl_py");
    EXPECT_EQ(v, L"2.4.0");
    ASSERT_TRUE(SoftwareComponents::ParseDistInfoDir(L"markdown_it_py-4.2.0.dist-info", n, v));
    EXPECT_EQ(n, L"markdown_it_py");
    ASSERT_TRUE(SoftwareComponents::ParseDistInfoDir(L"zope-interface-7.0.1.dist-info", n, v));
    EXPECT_EQ(n, L"zope-interface") << "a hyphen inside the name is not the split";
    EXPECT_EQ(v, L"7.0.1");
    EXPECT_FALSE(SoftwareComponents::ParseDistInfoDir(L"numpy", n, v));
    EXPECT_FALSE(SoftwareComponents::ParseDistInfoDir(L"noversion.dist-info", n, v));
    EXPECT_FALSE(SoftwareComponents::ParseDistInfoDir(L".dist-info", n, v));
}

TEST(SoftwareComponents, PythonMetadataNamesThePackageAndItsAuthor) {
    const wchar_t* kMeta =
        L"Metadata-Version: 2.4\n"
        L"Name: Markdown-It-Py\n"
        L"Version: 4.2.0\n"
        L"Summary: Python port of markdown-it\n"
        L"Author-email: NamePart <jane@example.org>\n"
        L"Project-URL: Documentation, https://markdown-it-py.readthedocs.io\n"
        L"Project-URL: Homepage, https://github.com/executablebooks/markdown-it-py\n";
    const SoftwareEntry e = SoftwareComponents::FromPythonMetadata(L"markdown_it_py-4.2.0.dist-info", kMeta);
    EXPECT_EQ(e.name, L"Markdown-It-Py");
    EXPECT_EQ(e.matchKey, L"markdown-it-py") << "PEP 503: the id has no case, no underscore, no dot";
    EXPECT_EQ(e.version, L"4.2.0");
    EXPECT_EQ(e.publisher, L"NamePart") << "the name in front of the address";
    EXPECT_EQ(e.description, L"Python port of markdown-it");
    EXPECT_EQ(e.urlInfo, L"https://github.com/executablebooks/markdown-it-py") << "the Homepage Project-URL";
    EXPECT_EQ(e.sources, std::vector<SoftwareSource>{ SoftwareSource::PythonPkg });
    EXPECT_EQ(e.category, W(SoftwareInventory::kCatPyPkg));

    // Nothing but the folder name: the name and version come from it.
    const SoftwareEntry bare = SoftwareComponents::FromPythonMetadata(L"markdown_it_py-4.2.0.dist-info", L"");
    EXPECT_EQ(bare.name, L"markdown_it_py");
    EXPECT_EQ(bare.version, L"4.2.0");
    EXPECT_EQ(bare.matchKey, L"markdown-it-py");

    const SoftwareEntry maintained = SoftwareComponents::FromPythonMetadata(
        L"aiohttp-3.13.3.dist-info",
        L"Name: aiohttp\nHome-page: https://aiohttp.readthedocs.io\nMaintainer-email: aiohttp team <team@aiohttp.org>\n");
    EXPECT_EQ(maintained.publisher, L"aiohttp team");
    EXPECT_EQ(maintained.urlInfo, L"https://aiohttp.readthedocs.io");
}

TEST(SoftwareComponents, FolderNamesReceiptsAndNpmrcLinesAreReadLeniently) {
    EXPECT_EQ(SoftwareComponents::PythonVersionFromFolder(L"Python313"), L"3.13");
    EXPECT_EQ(SoftwareComponents::PythonVersionFromFolder(L"Python313x64"), L"3.13");
    EXPECT_EQ(SoftwareComponents::PythonVersionFromFolder(L"Python310"), L"3.10");
    EXPECT_EQ(SoftwareComponents::PythonVersionFromFolder(L"Python"), L"");
    EXPECT_EQ(SoftwareComponents::PythonVersionFromFolder(L"CPython311"), L"");

    std::wstring n, v;
    ASSERT_TRUE(SoftwareComponents::ParseUvReceipt(
        L"[tool]\nrequirements = [{ name = \"browser-use\", version = \"0.8.4\" }]\npython = 'x'\n", n, v));
    EXPECT_EQ(n, L"browser-use");
    EXPECT_EQ(v, L"0.8.4");
    ASSERT_TRUE(SoftwareComponents::ParseUvReceipt(L"[tool]\nrequirements = [{ name = \"specify-cli\" }]\n", n, v));
    EXPECT_EQ(n, L"specify-cli");
    EXPECT_TRUE(v.empty()) << "an older receipt has the name only";
    EXPECT_FALSE(SoftwareComponents::ParseUvReceipt(L"[tool]\npython = 'x'\n", n, v));

    EXPECT_EQ(SoftwareComponents::NpmPrefixFromNpmrc(L"# a comment\nprefix=C:\\npm\nfund=false\n"), L"C:\\npm");
    EXPECT_EQ(SoftwareComponents::NpmPrefixFromNpmrc(L"prefix=\"D:\\Program Files\\nodejs\"\n"),
              L"D:\\Program Files\\nodejs");
    EXPECT_EQ(SoftwareComponents::NpmPrefixFromNpmrc(L"prefix=C:\\last-line-no-newline"), L"C:\\last-line-no-newline");
    EXPECT_EQ(SoftwareComponents::NpmPrefixFromNpmrc(L"registry=https://registry.npmmirror.com\n"), L"")
        << "the default";
    EXPECT_EQ(SoftwareComponents::NpmPrefixFromNpmrc(L"# prefix=C:\\ignored\n"), L"");
}

// ---- browsers -----------------------------------------------------------------------

TEST(SoftwareComponents, BrowserPreferencesKeepOnlyWhatTheUserInstalled) {
    const Json prefs = Parse(LR"({ "extensions": { "settings": {
      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa": { "location": 1, "from_webstore": true,
          "first_install_time": 13441004995877974, "manifest": { "name": "Monica", "version": "9.0.24", "author": "Monica, Inc." } },
      "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb": { "location": 10, "was_installed_by_default": true,
          "manifest": { "name": "Chrome Web Store payments" } },
      "cccccccccccccccccccccccccccccccc": { "location": 1, "was_installed_by_default": true,
          "manifest": { "name": "Google Docs Offline" } },
      "dddddddddddddddddddddddddddddddd": { "location": 9, "manifest": { "name": "Forced by policy" } },
      "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee": { "location": 4, "manifest": { "name": "My unpacked extension", "description": "dev" } },
      "ffffffffffffffffffffffffffffffff": { "location": 1,
          "first_install_time": "13441004894377242",
          "manifest": { "name": "Written as text" } }
    } } })");
    const fs::path profile = LR"(C:\Users\u\AppData\Local\Google\Chrome\User Data\Default)";
    const auto es = SoftwareComponents::FromBrowserPreferences(prefs, profile, L"Google Chrome");

    ASSERT_EQ(es.size(), 3u) << "two store installs and the unpacked one; no component, no default, no policy";
    const SoftwareEntry& monica = es[0];
    EXPECT_EQ(monica.name, L"Monica");
    EXPECT_EQ(monica.version, L"9.0.24");
    EXPECT_EQ(monica.publisher, L"Monica, Inc.");
    EXPECT_EQ(monica.installDate, L"2026-12-06") << "Chromium counts microseconds since 1601";
    EXPECT_EQ(monica.installDateSource, InstallDateSource::Package);
    EXPECT_EQ(monica.uninstall.componentId, L"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    EXPECT_EQ(monica.matchKey, L"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    EXPECT_EQ(monica.installLocation, (profile / L"Extensions" / L"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa").wstring());
    EXPECT_EQ(monica.sources, std::vector<SoftwareSource>{ SoftwareSource::BrowserExt });
    EXPECT_EQ(monica.category, W(SoftwareInventory::kCatBrowserExt));
    EXPECT_EQ(es[1].description, L"Google Chrome — dev");
    EXPECT_TRUE(es[1].installDate.empty()) << "no time recorded: none invented";
    EXPECT_EQ(es[1].installDateSource, InstallDateSource::None);
    EXPECT_EQ(es[2].name, L"Written as text");
    EXPECT_EQ(es[2].installDate, L"2026-12-06") << "the same instant, written as a string";
}

TEST(SoftwareComponents, DaysConvertFromEachManagersEpoch) {
    EXPECT_TRUE(SoftwareComponents::DayFromUnixMs(0).empty());
    EXPECT_TRUE(SoftwareComponents::DayFromWebkitUs(0).empty());
    EXPECT_EQ(SoftwareComponents::DayFromUnixMs(1767256800000), Narrow(LocalDayOfUnix(1767256800)));
    // The same instant in both epochs: Chromium's is microseconds since 1601.
    EXPECT_EQ(SoftwareComponents::DayFromWebkitUs((1767256800LL + 11644473600LL) * 1000000),
              SoftwareComponents::DayFromUnixMs(1767256800000));
    EXPECT_TRUE(SoftwareComponents::FolderCreatedDay(fs::path(L"C:\\no\\such\\dir-minisys-test")).empty());
}

// ---- the real machine (opt-in) ------------------------------------------------------

TEST(SoftwareComponents, TheRealFoldersCollectWithoutErrors) {
    if (::GetEnvironmentVariableW(L"MINISYS_TESTS_REAL_SCAN", nullptr, 0) == 0) {
        GTEST_SKIP() << "set MINISYS_TESTS_REAL_SCAN=1";
    }
    const std::atomic<bool> cancel{ false };
    InventoryConfig cfg;
    const auto es = SoftwareComponents::Collect(cfg, cancel);
    ASSERT_FALSE(es.empty()) << "this machine holds VS Code extensions and Python packages";
    for (const auto& e : es) {
        ASSERT_FALSE(e.name.empty());
        ASSERT_FALSE(e.matchKey.empty());
        EXPECT_TRUE(SoftwareInventory::IsComponent(e)) << WideToUtf8(e.name);
        EXPECT_TRUE(SoftwareInventory::IsComponentCategory(e.category)) << WideToUtf8(e.category);
        ASSERT_EQ(e.sources.size(), 1u) << "a component belongs to exactly one manager";
        EXPECT_TRUE(SoftwareInventory::IsComponentSource(e.sources.front()));
        if (!e.installLocation.empty()) {
            std::error_code ec;
            EXPECT_TRUE(fs::exists(fs::path(e.installLocation), ec)) << WideToUtf8(e.installLocation);
        }
    }
}

// ---- what the inventory does with them ----------------------------------------------

TEST(SoftwareComponents, TheDateSourceAndTheComponentFactsSurviveTheJsonFile) {
    InventorySnapshot s;
    SoftwareEntry program;
    program.name = L"Widget";
    program.matchKey = L"widget";
    program.category = L"dev";
    program.sources = { SoftwareSource::Arp64 };
    program.installDate = L"2026-01-02";
    program.installDateSource = InstallDateSource::RegistryKey;
    program.uninstall.keyWriteDate = L"2026-01-02";
    program.sizeBytes = 10;
    SoftwareEntry pkg = Component(SoftwareSource::NpmGlobal, L"left-pad");
    pkg.version = L"1.3.0";
    pkg.installDate = L"2026-03-04";
    pkg.installDateSource = InstallDateSource::FolderCreated;
    pkg.description = L"Left pad a string";
    pkg.sizeBytes = 5000;
    pkg.sizeSource = SizeSource::Measured;
    s.entries = { program, pkg };
    s.componentCount = 1;      // what Scan counted
    s.componentBytes = 5000;
    s.totalBytes = 10;

    std::wstring err;
    InventorySnapshot back;
    ASSERT_TRUE(SnapshotFromJson(SnapshotToJson(s), back, err)) << WideToUtf8(err);
    ASSERT_EQ(back.entries.size(), 2u);
    EXPECT_EQ(back.entries[0].installDateSource, InstallDateSource::RegistryKey);
    EXPECT_EQ(back.entries[0].uninstall.keyWriteDate, L"2026-01-02");
    EXPECT_EQ(back.entries[1].installDateSource, InstallDateSource::FolderCreated);
    EXPECT_EQ(back.entries[1].description, L"Left pad a string");
    EXPECT_EQ(back.entries[1].sizeSource, SizeSource::Measured);
    EXPECT_EQ(back.componentCount, 1u) << "recounted from the sources, whatever the summary said";
    EXPECT_EQ(back.componentBytes, 5000u);
    EXPECT_EQ(back.totalBytes, 10u) << "a package's size is not the programs'";

    // The report page says where each date comes from.
    const Json page = InventoryPageJson(s);
    const auto& rows = page.Get(L"entries").Items();
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[0].Get(L"dateNote").AsString(),
              SoftwareInventory::DateSourceLabel(InstallDateSource::RegistryKey));
    EXPECT_EQ(rows[1].Get(L"installDateSource").AsString(), L"folder");
    EXPECT_EQ(rows[1].Get(L"description").AsString(), L"Left pad a string");
    EXPECT_EQ(page.Get(L"summary").Get(L"components").AsNumber(), 1);

    // The id a component's manager takes is a fact: it travels with the file.
    SoftwareEntry ext = Component(SoftwareSource::VscodeExt, L"Python");
    ext.uninstall.componentId = L"ms-python.python";
    InventorySnapshot one;
    one.entries = { ext };
    InventorySnapshot oneBack;
    ASSERT_TRUE(SnapshotFromJson(SnapshotToJson(one), oneBack, err)) << WideToUtf8(err);
    ASSERT_EQ(oneBack.entries.size(), 1u);
    EXPECT_EQ(oneBack.entries[0].uninstall.componentId, L"ms-python.python");
}

TEST(SoftwareComponents, AFileFromBeforeV231HasRegisteredDates) {
    // No installDateSource in such a file: a date that is there was registered.
    Json entry = Json::Object();
    entry.Set(L"name", Json(std::wstring(L"Widget")));
    entry.Set(L"matchKey", Json(std::wstring(L"widget")));
    entry.Set(L"category", Json(std::wstring(L"dev")));
    entry.Set(L"installDate", Json(std::wstring(L"2026-01-02")));
    Json sources = Json::Array();
    sources.Push(Json(std::wstring(L"Arp64")));
    entry.Set(L"sources", std::move(sources));
    Json entries = Json::Array();
    entries.Push(std::move(entry));
    Json old = Json::Object();
    old.Set(L"schema", Json(std::wstring(L"minisys-software-inventory/1")));
    old.Set(L"entries", std::move(entries));

    InventorySnapshot s;
    std::wstring err;
    ASSERT_TRUE(SnapshotFromJson(old, s, err)) << WideToUtf8(err);
    ASSERT_EQ(s.entries.size(), 1u);
    EXPECT_EQ(s.entries[0].installDateSource, InstallDateSource::Registered);
    EXPECT_EQ(s.componentCount, 0u);
}

TEST(SoftwareComponents, TheDateSourcesAndTheComponentCategoriesHaveTheirSpellings) {
    for (InstallDateSource src : { InstallDateSource::Registered, InstallDateSource::Package,
                                   InstallDateSource::FolderCreated, InstallDateSource::RegistryKey }) {
        EXPECT_EQ(SoftwareInventory::ParseDateSource(SoftwareInventory::DateSourceKey(src)), src);
        EXPECT_FALSE(SoftwareInventory::DateSourceLabel(src).empty());
    }
    EXPECT_EQ(SoftwareInventory::ParseDateSource(L""), InstallDateSource::None);
    EXPECT_TRUE(SoftwareInventory::DateSourceLabel(InstallDateSource::None).empty()) << "no date, no label";

    // The four categories sit in the built-in table, after 安全与防护.
    const auto& cats = SoftwareInventory::BuiltinCategories();
    size_t security = cats.size(), last = 0;
    for (size_t i = 0; i < cats.size(); ++i) {
        if (cats[i].first == L"security") security = i;
        if (SoftwareInventory::IsComponentCategory(cats[i].first)) last = std::max(last, i);
    }
    ASSERT_LT(security, cats.size());
    EXPECT_EQ(last, security + 4);
    for (size_t i = security + 1; i <= last; ++i) {
        EXPECT_TRUE(SoftwareInventory::IsComponentCategory(cats[i].first)) << WideToUtf8(cats[i].first);
    }
    EXPECT_EQ(cats[last - 3].first, W(SoftwareInventory::kCatVscodeExt));
    EXPECT_EQ(cats[last].first, W(SoftwareInventory::kCatBrowserExt));
    EXPECT_FALSE(SoftwareInventory::IsComponentCategory(L"dev"));

    // A component is known by its source, whatever its name.
    EXPECT_TRUE(SoftwareInventory::IsComponent(Component(SoftwareSource::PythonPkg, L"git")));
    EXPECT_FALSE(SoftwareInventory::IsComponent(Component(SoftwareSource::Arp64, L"git")));
    EXPECT_STREQ(SoftwareInventory::SourceKey(SoftwareSource::UvTool), L"UvTool");
}

// ---- uninstall plans for components -------------------------------------------------

TEST(SoftwareComponents, NpmPackagesAreRemovedByNpmAndVscodeExtensionsByCode) {
    FakeDisk d;
    d.onPath(L"npm.cmd", LR"(C:\Program Files\nodejs\npm.cmd)");
    SoftwareEntry npm = Component(SoftwareSource::NpmGlobal, L"playwright");
    npm.installLocation = LR"(C:\npm\node_modules\playwright)";
    npm.uninstall.verifyPath = npm.installLocation;
    const Plan p = BuildPlan(npm, SoftwareUninstall::Options{}, d.env());
    EXPECT_EQ(p.method, Method::Npm);
    EXPECT_TRUE(p.blockReason.empty()) << WideToUtf8(p.blockReason);
    EXPECT_TRUE(p.canSilent && p.silent) << "a package manager has no interface to show";
    EXPECT_TRUE(IEndsWith(p.file, L"cmd.exe")) << WideToUtf8(p.file);
    EXPECT_NE(p.args.find(L"\"C:\\Program Files\\nodejs\\npm.cmd\" uninstall -g \"playwright\""), std::wstring::npos)
        << WideToUtf8(p.args);
    EXPECT_EQ(p.command, L"npm uninstall -g playwright") << "what the user is shown";
    EXPECT_EQ(p.verifyPath, npm.installLocation);
    EXPECT_FALSE(p.exitCodesKnown) << "npm documents no exit-code table";
    EXPECT_FALSE(p.needsElevation);
    EXPECT_TRUE(p.registryKey.empty());

    // npm not on the PATH: said so here, not left to a hidden window.
    FakeDisk bare;
    const Plan noNpm = BuildPlan(npm, SoftwareUninstall::Options{}, bare.env());
    EXPECT_NE(noNpm.blockReason.find(L"npm uninstall -g playwright"), std::wstring::npos) << WideToUtf8(noNpm.blockReason);
    EXPECT_EQ(noNpm.method, Method::None);

    // VS Code's command line is looked up where its per-user setup puts it.
    ScopedEnv local(L"LOCALAPPDATA", LR"(C:\fake-local)");
    d.add(LR"(C:\fake-local\Programs\Microsoft VS Code\bin\code.cmd)");
    SoftwareEntry ext = Component(SoftwareSource::VscodeExt, L"Python");
    ext.uninstall.componentId = L"ms-python.python";
    ext.installLocation = LR"(C:\Users\u\.vscode\extensions\ms-python.python-2026.14.0)";
    const Plan vp = BuildPlan(ext, SoftwareUninstall::Options{}, d.env());
    EXPECT_EQ(vp.method, Method::Vscode);
    EXPECT_TRUE(vp.blockReason.empty()) << WideToUtf8(vp.blockReason);
    EXPECT_EQ(vp.command, L"code --uninstall-extension ms-python.python");
    EXPECT_NE(vp.args.find(L"/d /c \"\"C:\\fake-local\\Programs\\Microsoft VS Code\\bin\\code.cmd\""
                           L" --uninstall-extension ms-python.python\""),
              std::wstring::npos) << WideToUtf8(vp.args);
    EXPECT_EQ(vp.verifyPath, ext.installLocation);
    EXPECT_TRUE(vp.canSilent && vp.silent);

    // Insiders extensions go with the Insiders command: not found through the
    // stable setup's folders or the PATH → blocked; a system setup is found
    // through Program Files.
    SoftwareEntry insiders = Component(SoftwareSource::VscodeExt, L"X");
    insiders.uninstall.componentId = L"x.y";
    insiders.installLocation = LR"(C:\Users\u\.vscode-insiders\extensions\x-1.0.0)";
    const Plan blocked = BuildPlan(insiders, SoftwareUninstall::Options{}, d.env());
    EXPECT_NE(blocked.blockReason.find(L"code.cmd"), std::wstring::npos) << WideToUtf8(blocked.blockReason);
    const std::wstring programFiles = EnvValue(L"ProgramFiles");
    if (!programFiles.empty()) {
        d.add((programFiles + LR"(\Microsoft VS Code Insiders\bin\code-insiders.cmd)").c_str());
        const Plan ip = BuildPlan(insiders, SoftwareUninstall::Options{}, d.env());
        EXPECT_TRUE(ip.blockReason.empty()) << WideToUtf8(ip.blockReason);
        EXPECT_EQ(ip.method, Method::Vscode);
        EXPECT_NE(ip.args.find(L"code-insiders.cmd\" --uninstall-extension x.y"), std::wstring::npos)
            << WideToUtf8(ip.args);
    }

    // Nothing in the three folders: whatever the PATH holds.
    SoftwareEntry onPath = Component(SoftwareSource::VscodeExt, L"X");
    onPath.uninstall.componentId = L"x.y";
    onPath.installLocation = LR"(C:\Users\u\.vscode\extensions\x-1.0.0)";
    FakeDisk pathOnly;
    pathOnly.onPath(L"code.cmd", LR"(C:\tools\bin\code.cmd)");
    const Plan pp = BuildPlan(onPath, SoftwareUninstall::Options{}, pathOnly.env());
    EXPECT_EQ(pp.method, Method::Vscode) << WideToUtf8(pp.blockReason);
    EXPECT_NE(pp.args.find(L"C:\\tools\\bin\\code.cmd"), std::wstring::npos) << WideToUtf8(pp.args);
}

TEST(SoftwareComponents, TheOtherManagersOnlyGetTheirCommandSpelledOut) {
    FakeDisk d;
    const Plan pip = BuildPlan(Component(SoftwareSource::PythonPkg, L"numpy"),
                               SoftwareUninstall::Options{}, d.env());
    EXPECT_EQ(pip.method, Method::None);
    EXPECT_NE(pip.blockReason.find(L"python -m pip uninstall numpy"), std::wstring::npos) << WideToUtf8(pip.blockReason);
    EXPECT_FALSE(pip.recommended) << "nothing MiniSys runs gets a tick… nor a checkbox at all";
    EXPECT_TRUE(pip.file.empty());

    const Plan uv = BuildPlan(Component(SoftwareSource::UvTool, L"browser-use"), SoftwareUninstall::Options{}, d.env());
    EXPECT_NE(uv.blockReason.find(L"uv tool uninstall browser-use"), std::wstring::npos);
    const Plan pnpm = BuildPlan(Component(SoftwareSource::PnpmGlobal, L"typescript"),
                                SoftwareUninstall::Options{}, d.env());
    EXPECT_NE(pnpm.blockReason.find(L"pnpm remove -g typescript"), std::wstring::npos);
    const Plan browser = BuildPlan(Component(SoftwareSource::BrowserExt, L"Monica"),
                                   SoftwareUninstall::Options{}, d.env());
    EXPECT_NE(browser.blockReason.find(L"chrome://extensions"), std::wstring::npos) << WideToUtf8(browser.blockReason);

    // MakeTarget is what the dialog is handed: a blocked one is not ticked.
    const Target t = MakeTarget(Component(SoftwareSource::PythonPkg, L"numpy"), d.env());
    EXPECT_FALSE(t.plan.recommended);
    EXPECT_FALSE(t.plan.blockReason.empty());
}

TEST(SoftwareComponents, AComponentsFolderIsItsRegistration) {
    const fs::path dir = TempDir(L"minisys-verifypath-");
    Target t;
    t.plan.verifyPath = dir.wstring();
    const Platform real = MakePlatform(nullptr);
    EXPECT_TRUE(real.registered(t)) << "the folder is there";
    std::error_code ec;
    fs::remove(dir, ec);
    EXPECT_FALSE(real.registered(t)) << "the manager removed it";

    // A registry key on top of it is not consulted: the folder is the fact.
    t.plan.registryKey = LR"(HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\MiniSysSelfTestSample)";
    EXPECT_FALSE(real.registered(t));
}

TEST(SoftwareComponents, WhatTheManagerDidBecomesTheVerdict) {
    Plan p;
    p.method = Method::Npm;
    p.verifyPath = LR"(C:\npm\node_modules\left-pad)";
    LaunchResult lr;
    lr.started = true;
    lr.exitCode = 1;
    Verdict v = Judge(p, lr, true);
    EXPECT_EQ(v.outcome, Outcome::Failed) << "npm could not remove it";
    EXPECT_NE(v.text.find(L"npm"), std::wstring::npos) << WideToUtf8(v.text);

    lr.exitCode = 0;
    p.method = Method::Vscode;
    v = Judge(p, lr, true);
    EXPECT_EQ(v.outcome, Outcome::NotCompleted) << WideToUtf8(v.text);
    EXPECT_NE(v.text.find(L"VS Code"), std::wstring::npos) << WideToUtf8(v.text);

    v = Judge(p, lr, false);
    ASSERT_EQ(v.outcome, Outcome::Success);
    EXPECT_EQ(v.text, L"已卸载（安装目录已消失）");

    // Nothing was started: the verdict is about that, not about the folder.
    v = Judge(p, LaunchResult{}, false);
    EXPECT_EQ(v.outcome, Outcome::Failed);
}

TEST(SoftwareComponents, ARunLaunchesTheManagerWithoutAWindowAndChecksTheFolder) {
    const fs::path dir = TempDir(L"minisys-run-");
    SoftwareEntry e = Component(SoftwareSource::NpmGlobal, L"left-pad");
    e.installLocation = dir.wstring();
    e.uninstall.verifyPath = dir.wstring();
    e.sizeBytes = 5000;
    FakeDisk d;
    d.onPath(L"npm.cmd", LR"(C:\Program Files\nodejs\npm.cmd)");
    Target t = MakeTarget(e, d.env());
    ASSERT_EQ(t.plan.method, Method::Npm);

    LaunchSpec seen;
    bool gone = false;
    Platform pf;
    pf.launch = [&](const LaunchSpec& spec, LaunchResult& out) {
        seen = spec;
        out.started = true;
        out.exitCode = 0;
        gone = true;   // npm removed the folder
        return true;
    };
    pf.registered = [&](const Target&) { return !gone; };
    RunState run;
    const Summary s = SoftwareUninstall::Run({ t }, run, pf, 0);
    EXPECT_EQ(s.total, 1u);
    EXPECT_EQ(s.success, 1u);
    EXPECT_EQ(s.freedBytes, 5000u);
    EXPECT_TRUE(seen.noConsole) << "the manager's command has nothing to show";
    EXPECT_TRUE(seen.silent);
    EXPECT_FALSE(seen.elevated);
    EXPECT_EQ(seen.args, t.plan.args);

    std::vector<RunState::Item> items;
    std::vector<std::wstring> notes;
    bool completed = false;
    Summary total;
    ASSERT_TRUE(run.Take(items, notes, completed, &total));
    EXPECT_TRUE(completed);
    ASSERT_FALSE(items.empty());
    EXPECT_EQ(items.back().outcome, Outcome::Success);
    EXPECT_EQ(items.back().text, L"已卸载（安装目录已消失）");

    // A blocked component (pip) is never launched.
    Target blocked = MakeTarget(Component(SoftwareSource::PythonPkg, L"numpy"), d.env());
    bool launched = false;
    Platform never;
    never.launch = [&](const LaunchSpec&, LaunchResult&) {
        launched = true;
        return true;
    };
    never.registered = [](const Target&) { return true; };
    RunState run2;
    const Summary s2 = SoftwareUninstall::Run({ blocked }, run2, never, 0);
    EXPECT_EQ(s2.failed, 1u);
    EXPECT_FALSE(launched);

    std::error_code ec;
    fs::remove(dir, ec);
}

} // namespace
} // namespace minisys
