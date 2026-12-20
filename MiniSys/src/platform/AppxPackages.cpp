// v2.29: MSIX / Store package enumeration for the 软件清单 page.
//
// This is the ONE translation unit compiled as C++20 (per-file LanguageStandard
// in MiniSys.vcxproj / MiniSysTests.vcxproj). C++/WinRT needs <coroutine>
// for the .get() below; under /std:c++17 it falls back to the deprecated
// <experimental/coroutine>, which MSVC 14.5x rejects outright (STL1011).
// Only plain structs cross the boundary back into the C++17 code.
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Management.Deployment.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.ApplicationModel.Core.h>
#include <winrt/Windows.Storage.h>

#include <windows.h>

#include "platform/AppxPackages.h"

#include <cstdio>
#include <thread>

namespace minisys {

namespace {

std::wstring Wide(winrt::hstring const& h) {
    return std::wstring(h.c_str(), h.size());
}

} // namespace

bool EnumerateAppxPackages(std::vector<AppxPackageInfo>& out, std::wstring& errorOut) {
    out.clear();
    errorOut.clear();

    std::thread worker([&] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        try {
            using namespace winrt::Windows::Management::Deployment;
            PackageManager pm;
            for (auto const& pkg : pm.FindPackagesForUser(L"")) {
                AppxPackageInfo info;
                auto id = pkg.Id();
                info.identityName = Wide(id.Name());
                info.familyName = Wide(id.FamilyName());
                auto v = id.Version();
                wchar_t vers[48] = {};
                swprintf_s(vers, L"%u.%u.%u.%u", v.Major, v.Minor, v.Build, v.Revision);
                info.version = vers;
                info.publisher = Wide(id.Publisher());
                info.publisherId = Wide(id.PublisherId());
                info.signatureKind = static_cast<int>(pkg.SignatureKind());
                info.isFramework = pkg.IsFramework();
                info.isResourcePackage = pkg.IsResourcePackage();
                info.isBundle = pkg.IsBundle();
                info.isDevelopmentMode = pkg.IsDevelopmentMode();
                try {
                    info.installLocation = Wide(pkg.InstalledLocation().Path());
                } catch (winrt::hresult_error const&) {
                    // Package without a readable folder (staged / being serviced).
                }
                try {
                    // Which name the Start menu shows. Packages with no launchable
                    // app (runtimes, codec extensions, shell extensions) return an
                    // empty list — hasAppEntry stays false and the inventory treats
                    // them as components.
                    auto entries = pkg.GetAppListEntriesAsync().get();
                    if (entries.Size() > 0) {
                        info.displayName = Wide(entries.GetAt(0).DisplayInfo().DisplayName());
                        info.hasAppEntry = true;
                    }
                } catch (winrt::hresult_error const&) {
                    // No app entry / resource lookup failed: keep the identity name.
                }
                out.push_back(std::move(info));
            }
        } catch (winrt::hresult_error const& e) {
            wchar_t buf[48] = {};
            swprintf_s(buf, L"0x%08X", static_cast<unsigned>(e.code().value));
            errorOut = L"PackageManager 不可用（" + std::wstring(buf) + L"）";
        } catch (...) {
            errorOut = L"PackageManager 枚举时发生未知错误";
        }
        winrt::uninit_apartment();
    });
    worker.join();
    return errorOut.empty();
}

} // namespace minisys
