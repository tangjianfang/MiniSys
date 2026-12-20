#pragma once
#include "core/Scanner.h"              // ProgressFn
#include "core/SoftwareInventory.h"

#include <atomic>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace minisys {

class Json;

// v2.31 (docs/DESIGN-v2.31-install-dates-and-components.md): the packages and
// extensions that were installed at run time — no installer, no Uninstall key.
// READ-ONLY: nothing here writes or removes anything.
//   • VS Code extensions     %USERPROFILE%\.vscode\extensions\extensions.json
//   • global Node packages   npm / pnpm / yarn / bun — each manager's global node_modules
//   • Python packages        site-packages of the registered Pythons and of the user site; uv tools
//   • browser extensions     Chrome / Edge — the ones the user installed
// The parsing functions are pure (JSON in, entries out), so the tests feed them
// made-up manifests; Collect() is the only part that knows the folders.
namespace SoftwareComponents {

namespace fs = std::filesystem;

// Reads one JSON file of an extension folder: <dir>/<fileName> (or a made-up
// one, in a test).
using PackageReader = std::function<bool(const fs::path& dir, const wchar_t* fileName, Json& out)>;

std::vector<SoftwareEntry> Collect(const InventoryConfig& cfg, const std::atomic<bool>& cancel,
                                   const ProgressFn& progress = nullptr);

// ---- pure ------------------------------------------------------------------------
std::vector<SoftwareEntry> FromVscodeManifest(const Json& manifest, const fs::path& extDir,
                                              const PackageReader& readPackage);
// A field of a VS Code package.json as the application shows it: a value
// written "%key%" names an entry of package.nls.json (a string, or an object
// with a "message"); a key that is not there leaves the text as it is.
std::wstring ManifestText(const Json& packageJson, const wchar_t* field, const Json& nls);
// A number that may be written as text: Chromium's preferences file keeps
// 64-bit integers in strings, because a JSON number cannot hold them.
long long NumberValue(const Json& v);
SoftwareEntry FromNodePackage(const Json& packageJson, const fs::path& dir,
                              SoftwareSource src);
// "<name>-<version>.dist-info" → name, version. False for anything else.
bool ParseDistInfoDir(const std::wstring& dirName, std::wstring& name, std::wstring& version);
// Name / Version / Summary / author / home page of a METADATA head.
SoftwareEntry FromPythonMetadata(const std::wstring& distInfoDirName, const std::wstring& metadata);

// What a dist-info's RECORD says — "a CSV file containing one record (line)
// per installed file", each "the file's path, the hash of the contents, and
// its size" (PyPA, Recording installed projects).
struct RecordInfo {
    unsigned long long bytes = 0;    // the size column, summed
    bool hasSizes = false;           // at least one record carried a size
    // Where the package is: the folder that holds most of it, closing slash
    // included ("numpy/", "nvidia/cudnn/"), or its one file ("six.py"); ""
    // when the record lists nothing inside site-packages.
    std::wstring where;
};
RecordInfo ReadRecord(const std::wstring& csv);
// The user's extensions among extensions.settings: the browser's own
// component extensions and policy pushes are left out.
std::vector<SoftwareEntry> FromBrowserPreferences(const Json& preferences,
                                                  const std::filesystem::path& profileDir,
                                                  const wchar_t* browser);
// name / version out of a uv receipt's requirements; false when unreadable.
bool ParseUvReceipt(const std::wstring& receipt, std::wstring& name, std::wstring& version);

// Days, "yyyy-MM-dd" local time; "" when the input says nothing.
std::wstring DayFromUnixMs(long long ms);        // VS Code's installedTimestamp
std::wstring DayFromWebkitUs(long long us);      // Chromium's first_install_time
std::wstring FolderCreatedDay(const std::filesystem::path& dir);
// The prefix a user wrote into ~/.npmrc ("prefix=C:\npm"); "" for the default.
std::wstring NpmPrefixFromNpmrc(const std::wstring& text);
// "3.13" out of "Python313"; "" for any other name.
std::wstring PythonVersionFromFolder(const std::wstring& folderName);

} // namespace SoftwareComponents
} // namespace minisys
