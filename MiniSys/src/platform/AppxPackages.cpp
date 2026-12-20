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
#include <ctime>
#include <mutex>
#include <thread>

namespace minisys {

namespace {

std::wstring Wide(winrt::hstring const& h) {
    return std::wstring(h.c_str(), h.size());
}


// Keeps the process's multithreaded apartment (MTA) alive for as long as the
// process runs. The Deployment API leaves work on the thread pool after an
// async call has completed; that work runs in the MTA. When the thread the
// call ran on is the process's only MTA thread, its uninit_apartment() tears
// the apartment down, and the leftover work fails fast a few hundred
// milliseconds later — on its own thread, so nothing can catch it (v2.30: the
// unit tests saw it as a crash in an unrelated test that ran next). One idle
// thread that never leaves the apartment makes every later teardown harmless.
void EnsureApartmentKeeper() {
    static std::once_flag once;
    std::call_once(once, [] {
        std::thread([] {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (done) {
                WaitForSingleObject(done, INFINITE);   // the process ends first
                CloseHandle(done);
            } else {
                Sleep(INFINITE);
            }
        }).detach();
    });
}

} // namespace

bool EnumerateAppxPackages(std::vector<AppxPackageInfo>& out, std::wstring& errorOut) {
    EnsureApartmentKeeper();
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
                info.fullName = Wide(id.FullName());
                try {
                    // Package.InstalledDate: the day the package was installed
                    // or last updated.
                    std::time_t t = winrt::clock::to_time_t(pkg.InstalledDate());
                    std::tm tmv{};
                    if (localtime_s(&tmv, &t) == 0) {
                        wchar_t day[16] = {};
                        swprintf_s(day, L"%04d-%02d-%02d", tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday);
                        info.installedDate = day;
                    }
                } catch (winrt::hresult_error const&) {
                    // No readable date: stays "".
                }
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

bool IsAppxPackageInstalled(const std::wstring& fullName) {
    EnsureApartmentKeeper();
    bool installed = false;
    std::thread worker([&] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        try {
            using namespace winrt::Windows::Management::Deployment;
            installed = PackageManager().FindPackageForUser(L"", winrt::hstring(fullName)) != nullptr;
        } catch (winrt::hresult_error const&) {
            installed = false;
        } catch (...) {
            installed = false;
        }
        winrt::uninit_apartment();
    });
    worker.join();
    return installed;
}

bool RemoveAppxPackage(const std::wstring& fullName, std::wstring& errorOut) {
    EnsureApartmentKeeper();
    errorOut.clear();
    std::thread worker([&] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        try {
            using namespace winrt::Windows::Management::Deployment;
            // Blocks until the removal finishes — "This request can't be
            // canceled" (Microsoft Learn), so there is no progress to report.
            DeploymentResult result = PackageManager()
                .RemovePackageAsync(winrt::hstring(fullName), RemovalOptions::None).get();
            wchar_t code[24] = {};
            swprintf_s(code, L"0x%08X", static_cast<unsigned>(result.ExtendedErrorCode().value));
            if (!result.ErrorText().empty() || result.ExtendedErrorCode() < 0) {
                errorOut = L"Windows 报告卸载失败：" + Wide(result.ErrorText()) + L"（" + code + L"）";
            }
        } catch (winrt::hresult_error const& e) {
            wchar_t buf[48] = {};
            swprintf_s(buf, L"0x%08X", static_cast<unsigned>(e.code().value));
            errorOut = L"Windows 未能移除该应用包：" + Wide(e.message()) + L"（" + std::wstring(buf) + L"）";
        } catch (...) {
            errorOut = L"Windows 未能移除该应用包（未知错误）";
        }
        winrt::uninit_apartment();
    });
    worker.join();
    return errorOut.empty();
}

} // namespace minisys
