#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <thread>
#include <vector>
#include <sys/stat.h>

#include "PackageManagerImplementation.h"
#include "RuntimeConfigPayload.h"
#include "UtilsMemorySize.h"
#include "ServiceMock.h"
#include "common/L0Expect.hpp"
#include "common/L0TestTypes.hpp"

namespace {

using WPEFramework::Core::ERROR_BAD_REQUEST;
using WPEFramework::Core::ERROR_GENERAL;
using WPEFramework::Core::ERROR_INVALID_PARAMETER;
using WPEFramework::Core::ERROR_INVALID_SIGNATURE;
using WPEFramework::Core::ERROR_NONE;
using WPEFramework::Core::ERROR_NOT_SUPPORTED;

class FakeDownloaderNotification final : public WPEFramework::Exchange::IPackageDownloader::INotification {
public:
    FakeDownloaderNotification()
        : _refCount(1)
        , downloadStatusCount(0)
    {
    }

    uint32_t AddRef() const override
    {
        return _refCount.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    uint32_t Release() const override
    {
        const uint32_t remaining = _refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (0U == remaining) {
            delete this;
            return WPEFramework::Core::ERROR_DESTRUCTION_SUCCEEDED;
        }
        return WPEFramework::Core::ERROR_NONE;
    }

    void* QueryInterface(const uint32_t id) override
    {
        if (id == WPEFramework::Exchange::IPackageDownloader::INotification::ID) {
            AddRef();
            return static_cast<WPEFramework::Exchange::IPackageDownloader::INotification*>(this);
        }
        return nullptr;
    }

    void OnAppDownloadStatus(WPEFramework::Exchange::IPackageDownloader::IPackageInfoIterator* const) override
    {
        downloadStatusCount++;
    }

    mutable std::atomic<uint32_t> _refCount;
    std::atomic<uint32_t> downloadStatusCount;
};

class FakeInstallerNotification final : public WPEFramework::Exchange::IPackageInstaller::INotification {
public:
    FakeInstallerNotification()
        : _refCount(1)
        , installStatusCount(0)
        , lastInstallStatus()
        , installStatuses()
    {
    }

    uint32_t AddRef() const override
    {
        return _refCount.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    uint32_t Release() const override
    {
        const uint32_t remaining = _refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (0U == remaining) {
            delete this;
            return WPEFramework::Core::ERROR_DESTRUCTION_SUCCEEDED;
        }
        return WPEFramework::Core::ERROR_NONE;
    }

    void* QueryInterface(const uint32_t id) override
    {
        if (id == WPEFramework::Exchange::IPackageInstaller::INotification::ID) {
            AddRef();
            return static_cast<WPEFramework::Exchange::IPackageInstaller::INotification*>(this);
        }
        return nullptr;
    }

    void OnAppInstallationStatus(const std::string& status) override
    {
        lastInstallStatus = status;
        installStatuses.push_back(status);
        installStatusCount++;
    }

    mutable std::atomic<uint32_t> _refCount;
    std::atomic<uint32_t> installStatusCount;
    std::string lastInstallStatus;
    std::vector<std::string> installStatuses;
};

struct ImplFixture {
    L0Test::FakeStorageManager storage;
    L0Test::ServiceMock::FakeSubSystem subSystem;
    L0Test::ServiceMock::FakeTelemetryMetrics telemetry;
    L0Test::ServiceMock service;
    WPEFramework::Plugin::PackageManagerImplementation* impl;

    explicit ImplFixture(const std::string &configLine = "{\"downloadDir\":\"/tmp/\"}")
        : storage()
        , subSystem()
        , telemetry()
        , service([this, &configLine]() {
            L0Test::ServiceMock::Config config(&storage, &subSystem, &telemetry);
            config.configLine = configLine;
            return config;
        }())
        , impl(WPEFramework::Core::Service<WPEFramework::Plugin::PackageManagerImplementation>::Create<
            WPEFramework::Plugin::PackageManagerImplementation>())
    {
    }

    ~ImplFixture()
    {
        if (impl != nullptr) {
            impl->Deinitialize(&service);
            impl->Release();
            impl = nullptr;
        }
    }

    uint32_t Initialize()
    {
        const uint32_t rc = impl->Initialize(&service);
        if (rc == ERROR_NONE) {
            // The marker is written before telemetry; retain the fixture until the
            // background initialization has completed its final shell access.
            for (uint32_t i = 0; i < 500; ++i) {
                if (0U < telemetry.recordCalls.load()) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
        return rc;
    }
};

} // namespace

uint32_t Test_PM_Impl_InitializeAndDeinitialize()
{
    L0Test::TestResult tr;
    ImplFixture fx;

    const auto result = fx.Initialize();
    L0Test::ExpectEqU32(tr, result, ERROR_NONE, "Initialize() returns ERROR_NONE with valid service and storage manager");

    return tr.failures;
}

uint32_t Test_PM_Impl_UnlockReleasesUpgradedAwayVersionFirst()
{
    L0Test::TestResult tr;
    packagemanager::IPackageImplDummy::UnlockCalls().clear();
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");
    uint32_t lockId = 0;
    std::string path;
    std::string config;
    WPEFramework::Exchange::IPackageHandler::ILockIterator* dependencies = nullptr;
    L0Test::ExpectEqU32(tr,
        fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
            lockId, path, config, dependencies), ERROR_NONE, "Lock() the original version");
    if (dependencies != nullptr) {
        dependencies->Release();
        dependencies = nullptr;
    }
    WPEFramework::Exchange::IPackageInstaller::FailReason reason = WPEFramework::Exchange::IPackageInstaller::FailReason::NONE;
    L0Test::ExpectEqU32(tr, fx.impl->Install("YouTube", nullptr, "/tmp/youtube_200.pkg", reason), ERROR_NONE,
        "Install() remains allowed while the original version is locked");
    L0Test::ExpectEqU32(tr,
        fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
            lockId, path, config, dependencies), WPEFramework::Core::ERROR_INPROGRESS,
        "Lock() cannot acquire the upgrade while the original version is locked");
    if (dependencies != nullptr) {
        dependencies->Release();
        dependencies = nullptr;
    }
    L0Test::ExpectEqU32(tr, fx.impl->Install("YouTube", nullptr, "/tmp/youtube_300.pkg", reason), ERROR_NONE,
        "A third version can be installed while the original version is locked");
    L0Test::ExpectEqU32(tr,
        fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
            lockId, path, config, dependencies), WPEFramework::Core::ERROR_INPROGRESS,
        "A third version cannot create a second stale locked version");
    if (dependencies != nullptr) {
        dependencies->Release();
        dependencies = nullptr;
    }

    L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_NONE, "First Unlock() releases a locked version");
    const auto &calls = packagemanager::IPackageImplDummy::UnlockCalls();
    const auto stale = calls.find({"YouTube", "100.1.24"});
    L0Test::ExpectTrue(tr, calls.size() == 1 && stale != calls.end() && stale->second == 1,
        "The upgraded-away version is released before the installed one");

    L0Test::ExpectEqU32(tr,
        fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
            lockId, path, config, dependencies), ERROR_NONE,
        "Relaunch locks the current installation after the original version is released");
    L0Test::ExpectEqStr(tr, path, "/tmp/package-locks/YouTube/300.0.0",
        "Relaunch selects the most recently installed version");
    if (dependencies != nullptr) {
        dependencies->Release();
    }
    L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_NONE, "Second Unlock() releases the installed version");
    const auto current = calls.find({"YouTube", "300.0.0"});
    L0Test::ExpectTrue(tr, current != calls.end() && current->second == 1,
        "The installed version's backend lock is then released");
    return tr.failures;
}

uint32_t Test_PM_Impl_UnlockReleasesStaleLockAfterFailedReinstall()
{
    L0Test::TestResult tr;
    packagemanager::IPackageImplDummy::UnlockCalls().clear();
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");
    uint32_t lockId = 0;
    std::string path;
    std::string config;
    WPEFramework::Exchange::IPackageHandler::ILockIterator* dependencies = nullptr;
    L0Test::ExpectEqU32(tr,
        fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
            lockId, path, config, dependencies), ERROR_NONE, "Lock() the original version");
    if (dependencies != nullptr) {
        dependencies->Release();
        dependencies = nullptr;
    }
    WPEFramework::Exchange::IPackageInstaller::FailReason reason = WPEFramework::Exchange::IPackageInstaller::FailReason::NONE;
    L0Test::ExpectEqU32(tr, fx.impl->Install("YouTube", nullptr, "/tmp/youtube_200.pkg", reason), ERROR_NONE,
        "Install() the upgrade while the original version is locked");
    L0Test::ExpectEqU32(tr,
        fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
            lockId, path, config, dependencies), WPEFramework::Core::ERROR_INPROGRESS,
        "The newly installed version cannot be locked until the original version is released");
    if (dependencies != nullptr) {
        dependencies->Release();
    }
    L0Test::ExpectTrue(tr, fx.impl->Install("YouTube", nullptr, "/tmp/youtube_install_fail.pkg", reason) != ERROR_NONE,
        "Reinstalling the locked original version fails");

    L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_NONE, "First Unlock() releases a locked version");
    const auto &calls = packagemanager::IPackageImplDummy::UnlockCalls();
    const auto stale = calls.find({"YouTube", "100.1.24"});
    L0Test::ExpectTrue(tr, calls.size() == 1 && stale != calls.end() && stale->second == 1,
        "The stale lock is released even though its reinstall left it in INSTALL_FAILURE");
    return tr.failures;
}

uint32_t Test_PM_Impl_UnlockFailurePreservesReferenceCount()
{
    L0Test::TestResult tr;
    packagemanager::IPackageImplDummy::UnlockCalls().clear();
    ImplFixture fx("{\"downloadDir\":\"/tmp/\",\"testUnlock\":\"unlock-fail-once\"}");
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");
    uint32_t lockId = 0;
    std::string path;
    std::string config;
    WPEFramework::Exchange::IPackageHandler::ILockIterator* dependencies = nullptr;
    WPEFramework::Exchange::IPackageInstaller::FailReason reason = WPEFramework::Exchange::IPackageInstaller::FailReason::NONE;
    L0Test::ExpectEqU32(tr, fx.impl->Install("YouTube", nullptr, "/tmp/youtube_200.pkg", reason), ERROR_NONE,
        "Install() the replacement before acquiring a lock");
    L0Test::ExpectEqU32(tr,
        fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
            lockId, path, config, dependencies), ERROR_NONE, "Lock() the installed version");
    if (dependencies != nullptr) {
        dependencies->Release();
        dependencies = nullptr;
    }
    L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_GENERAL, "Final close reports the injected release failure");
    L0Test::ExpectEqU32(tr,
        fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
            lockId, path, config, dependencies), ERROR_NONE, "A new holder can acquire a lock before cleanup is retried");
    if (dependencies != nullptr) {
        dependencies->Release();
    }
    L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_NONE, "Retry closes only the failed holder's reference");
    const auto pending = packagemanager::IPackageImplDummy::UnlockCalls().find({"YouTube", "200.0.0"});
    L0Test::ExpectTrue(tr, pending != packagemanager::IPackageImplDummy::UnlockCalls().end() && pending->second == 1,
        "Cleanup retry does not release the new holder's backend lock");
    L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_NONE, "The new holder's close finishes the remaining backend release");
    const auto &calls = packagemanager::IPackageImplDummy::UnlockCalls();
    const auto newCall = calls.find({"YouTube", "200.0.0"});
    L0Test::ExpectTrue(tr, newCall != calls.end() && newCall->second == 2, "Only the failed release is retried");
    return tr.failures;
}

uint32_t Test_PM_Impl_UnlockUsesDevelopReferenceCounts()
{
    L0Test::TestResult tr;
    packagemanager::IPackageImplDummy::UnlockCalls().clear();
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");
    uint32_t lockId = 0;
    std::string path;
    std::string config;
    WPEFramework::Exchange::IPackageHandler::ILockIterator* dependencies = nullptr;
    for (uint32_t acquisition = 0; acquisition < 2; ++acquisition) {
        L0Test::ExpectEqU32(tr,
            fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
                lockId, path, config, dependencies), ERROR_NONE, "Acquire another reference to the same version");
        L0Test::ExpectEqU32(tr, lockId, acquisition + 1, "Lock IDs reflect develop's per-version reference count");
        if (dependencies != nullptr) {
            dependencies->Release();
            dependencies = nullptr;
        }
    }
    L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_NONE, "First close decrements the version's reference count");
    L0Test::ExpectTrue(tr, packagemanager::IPackageImplDummy::UnlockCalls().empty(), "The backend remains locked while one reference exists");
    bool locked = false;
    std::string gateway;
    L0Test::ExpectEqU32(tr, fx.impl->GetLockedInfo("YouTube", path, config, gateway, locked), ERROR_NONE,
        "GetLockedInfo() succeeds with one remaining reference");
    L0Test::ExpectTrue(tr, locked, "The remaining reference retains the version lock");
    L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_NONE, "Final close releases that version's backend lock");
    const auto &calls = packagemanager::IPackageImplDummy::UnlockCalls();
    const auto released = calls.find({"YouTube", "100.1.24"});
    L0Test::ExpectTrue(tr, released != calls.end() && released->second == 1,
        "The backend lock is released exactly once, as in develop");
    return tr.failures;
}

#ifdef USE_LIBPACKAGE_RALF
uint32_t Test_PM_Impl_RetryRuntimeUnlockProcessesBlockedUninstall()
{
    L0Test::TestResult tr;
    packagemanager::IPackageImplDummy::UnlockCalls().clear();
    ImplFixture fx(R"({"downloadDir":"/tmp/","testRuntime":"test-runtime","testUnlock":"unlock-fail-once"})");
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() seeds the application and its runtime");
    uint32_t lockId = 0;
    std::string path;
    std::string config;
    std::string gateway;
    WPEFramework::Exchange::IPackageHandler::ILockIterator* dependencies = nullptr;
    L0Test::ExpectEqU32(tr,
        fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
            lockId, path, config, dependencies), ERROR_NONE, "Lock() acquires the application and runtime");
    if (dependencies != nullptr) {
        dependencies->Release();
    }

    std::string errorReason;
    L0Test::ExpectEqU32(tr, fx.impl->Uninstall("TestRuntime", errorReason), ERROR_GENERAL,
        "Runtime uninstall is blocked while the application holds its dependency lock");
    L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_GENERAL,
        "The application unlock succeeds but the runtime unlock fails once");
    bool locked = true;
    L0Test::ExpectEqU32(tr, fx.impl->GetLockedInfo("YouTube", path, config, gateway, locked), ERROR_NONE,
        "The application's lock remains queryable after partial cleanup");
    L0Test::ExpectTrue(tr, !locked, "The application's reference was already released");
    L0Test::ExpectEqU32(tr, fx.impl->GetLockedInfo("TestRuntime", path, config, gateway, locked), ERROR_NONE,
        "The failed runtime lock remains queryable");
    L0Test::ExpectTrue(tr, locked, "The failed runtime release retains its reference");

    L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_NONE,
        "Retry releases the pending runtime without requiring an application lock");
    WPEFramework::Exchange::IPackageInstaller::InstallState state =
        WPEFramework::Exchange::IPackageInstaller::InstallState::UNINSTALL_BLOCKED;
    L0Test::ExpectEqU32(tr, fx.impl->PackageState("TestRuntime", state), ERROR_NONE,
        "Runtime state remains queryable after cleanup");
    L0Test::ExpectTrue(tr, state == WPEFramework::Exchange::IPackageInstaller::InstallState::UNINSTALLED,
        "Successful retry processes the runtime's deferred uninstall");
    const auto& calls = packagemanager::IPackageImplDummy::UnlockCalls();
    const auto appRelease = calls.find({"YouTube", "100.1.24"});
    const auto runtimeRelease = calls.find({"TestRuntime", "200.0.0"});
    L0Test::ExpectTrue(tr, appRelease != calls.end() && appRelease->second == 1,
        "Retry never releases the application's backend lock twice");
    L0Test::ExpectTrue(tr, runtimeRelease != calls.end() && runtimeRelease->second == 2,
        "The failed runtime release is retried once");
    L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_GENERAL,
        "A completed dependency release is not retried again");
    return tr.failures;
}

uint32_t Test_PM_Impl_RuntimeUnlockRetryBlocksNewHolder()
{
    L0Test::TestResult tr;
    for (const bool upgrade : {false, true}) {
        packagemanager::IPackageImplDummy::UnlockCalls().clear();
        ImplFixture fx(R"({"downloadDir":"/tmp/","testRuntime":"test-runtime","testUnlock":"unlock-fail-once"})");
        L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() seeds the application and its runtime");
        uint32_t lockId = 0;
        std::string path;
        std::string config;
        std::string gateway;
        WPEFramework::Exchange::IPackageHandler::ILockIterator* dependencies = nullptr;
        for (uint32_t acquisition = 0; acquisition < 2; ++acquisition) {
            L0Test::ExpectEqU32(tr,
                fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
                    lockId, path, config, dependencies), ERROR_NONE, "Acquire an application and runtime reference");
            if (dependencies != nullptr) {
                dependencies->Release();
                dependencies = nullptr;
            }
        }

        L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_NONE,
            "The first holder releases both references without backend cleanup");
        L0Test::ExpectTrue(tr, packagemanager::IPackageImplDummy::UnlockCalls().empty(),
            "The remaining holder retains both backend locks");
        L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_GENERAL,
            "The last holder's runtime unlock fails");
        if (upgrade) {
            WPEFramework::Exchange::IPackageInstaller::FailReason reason =
                WPEFramework::Exchange::IPackageInstaller::FailReason::NONE;
            L0Test::ExpectEqU32(tr, fx.impl->Install("YouTube", nullptr, "/tmp/youtube_200.pkg", reason), ERROR_NONE,
                "Installing a replacement remains allowed during pending runtime cleanup");
        }

        L0Test::ExpectEqU32(tr,
            fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
                lockId, path, config, dependencies), WPEFramework::Core::ERROR_INPROGRESS,
            "No new holder can acquire a reference before dependency cleanup completes");
        if (dependencies != nullptr) {
            dependencies->Release();
            dependencies = nullptr;
        }
        bool locked = true;
        L0Test::ExpectEqU32(tr, fx.impl->GetLockedInfo("YouTube", path, config, gateway, locked), ERROR_NONE,
            "The application remains queryable while runtime cleanup is pending");
        L0Test::ExpectTrue(tr, !locked, "The rejected acquisition does not create an application reference");
        L0Test::ExpectEqU32(tr, fx.impl->GetLockedInfo("TestRuntime", path, config, gateway, locked), ERROR_NONE,
            "The pending runtime remains queryable");
        L0Test::ExpectTrue(tr, locked, "The failed runtime release retains its reference");
        L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_NONE,
            "Retry completes only the old holder's runtime cleanup");
        const auto& calls = packagemanager::IPackageImplDummy::UnlockCalls();
        const auto appRelease = calls.find({"YouTube", "100.1.24"});
        const auto runtimeRelease = calls.find({"TestRuntime", "200.0.0"});
        L0Test::ExpectTrue(tr, appRelease != calls.end() && appRelease->second == 1,
            "Dependency retry does not repeat the application's backend release");
        L0Test::ExpectTrue(tr, runtimeRelease != calls.end() && runtimeRelease->second == 2,
            "Dependency retry completes the failed runtime backend release");

        L0Test::ExpectEqU32(tr,
            fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
                lockId, path, config, dependencies), ERROR_NONE,
            "A new holder can acquire the current installation after cleanup");
        L0Test::ExpectEqStr(tr, path,
            upgrade ? "/tmp/package-locks/YouTube/200.0.0" : "/tmp/package-locks/YouTube/100.1.24",
            "The new holder locks the current installed version");
        if (dependencies != nullptr) {
            dependencies->Release();
            dependencies = nullptr;
        }
        L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_NONE,
            "The new holder's normal close releases its application and runtime references");
        L0Test::ExpectEqU32(tr, fx.impl->GetLockedInfo("YouTube", path, config, gateway, locked), ERROR_NONE,
            "The new application's lock remains queryable after close");
        L0Test::ExpectTrue(tr, !locked, "A successful normal close leaves no application reference");
        L0Test::ExpectEqU32(tr, fx.impl->GetLockedInfo("TestRuntime", path, config, gateway, locked), ERROR_NONE,
            "The runtime remains queryable after close");
        L0Test::ExpectTrue(tr, !locked, "A successful normal close leaves no runtime reference");
    }
    return tr.failures;
}

uint32_t Test_PM_Impl_ApplicationUnlockFailurePreservesRuntime()
{
    L0Test::TestResult tr;
    packagemanager::IPackageImplDummy::UnlockCalls().clear();
    ImplFixture fx(R"({"downloadDir":"/tmp/","testRuntime":"test-runtime","testUnlock":"application-unlock-fail-once"})");
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() seeds the application and its runtime");
    uint32_t lockId = 0;
    std::string path;
    std::string config;
    std::string gateway;
    WPEFramework::Exchange::IPackageHandler::ILockIterator* dependencies = nullptr;
    L0Test::ExpectEqU32(tr,
        fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
            lockId, path, config, dependencies), ERROR_NONE, "Lock() acquires the application and runtime");
    if (dependencies != nullptr) {
        dependencies->Release();
    }

    L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_GENERAL, "The application's backend unlock fails once");
    const auto& calls = packagemanager::IPackageImplDummy::UnlockCalls();
    L0Test::ExpectTrue(tr, calls.find({"TestRuntime", "200.0.0"}) == calls.end(),
        "Application unlock failure must not release its runtime dependency");
    bool locked = false;
    L0Test::ExpectEqU32(tr, fx.impl->GetLockedInfo("TestRuntime", path, config, gateway, locked), ERROR_NONE,
        "The runtime's lock remains queryable");
    L0Test::ExpectTrue(tr, locked, "The failed application still retains its runtime lock");
    L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_NONE,
        "Retry releases the application and its runtime together");
    return tr.failures;
}
#endif

uint32_t Test_PM_Impl_DownloaderRegisterUnregister()
{
    L0Test::TestResult tr;
    ImplFixture fx;

    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    auto* notif = new FakeDownloaderNotification();
    L0Test::ExpectEqU32(tr, fx.impl->Register(notif), ERROR_NONE, "Downloader Register() returns ERROR_NONE");
    L0Test::ExpectEqU32(tr, fx.impl->Unregister(notif), ERROR_NONE, "Downloader Unregister() returns ERROR_NONE");
    notif->Release();

    return tr.failures;
}

uint32_t Test_PM_Impl_InstallerRegisterUnregister()
{
    L0Test::TestResult tr;
    ImplFixture fx;

    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    auto* notif = new FakeInstallerNotification();
    L0Test::ExpectEqU32(tr, fx.impl->Register(notif), ERROR_NONE, "Installer Register() returns ERROR_NONE");
    L0Test::ExpectEqU32(tr, fx.impl->Unregister(notif), ERROR_NONE, "Installer Unregister() returns ERROR_NONE");
    notif->Release();

    return tr.failures;
}

uint32_t Test_PM_Impl_UnregisterUnknownNotification()
{
    L0Test::TestResult tr;
    ImplFixture fx;

    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    auto* d = new FakeDownloaderNotification();
    auto* i = new FakeInstallerNotification();
    L0Test::ExpectEqU32(tr, fx.impl->Unregister(d), ERROR_GENERAL, "Downloader Unregister() of unknown notification returns ERROR_GENERAL");
    L0Test::ExpectEqU32(tr, fx.impl->Unregister(i), ERROR_GENERAL, "Installer Unregister() of unknown notification returns ERROR_GENERAL");
    d->Release();
    i->Release();

    return tr.failures;
}

uint32_t Test_PM_Impl_ListPackagesAndPackageStateForDummyData()
{
    L0Test::TestResult tr;
    ImplFixture fx;

    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    WPEFramework::Exchange::IPackageInstaller::IPackageIterator* packages = nullptr;
    L0Test::ExpectEqU32(tr, fx.impl->ListPackages(packages), ERROR_NONE, "ListPackages() returns ERROR_NONE");
    L0Test::ExpectTrue(tr, packages != nullptr, "ListPackages() returns non-null iterator");
    if (packages != nullptr) {
        WPEFramework::Exchange::IPackageInstaller::Package package;
        bool foundPackage = false;
        while (packages->Next(package)) {
            if (package.packageId == "YouTube" && package.version == "100.1.24") {
                foundPackage = true;
                L0Test::ExpectEqStr(tr,
                                    package.digest,
                                    "dummy-md5-youtube-100124",
                                    "ListPackages() returns digest populated from ConfigMetaData.md5Hash");
                break;
            }
        }
        L0Test::ExpectTrue(tr, foundPackage, "ListPackages() contains dummy package entry");
    }

    WPEFramework::Exchange::IPackageInstaller::InstallState state = WPEFramework::Exchange::IPackageInstaller::InstallState::UNINSTALLED;
    L0Test::ExpectEqU32(tr,
                        fx.impl->PackageState("YouTube", state),
                        ERROR_NONE,
                        "PackageState() for dummy package returns ERROR_NONE");
    L0Test::ExpectTrue(tr,
                       state == WPEFramework::Exchange::IPackageInstaller::InstallState::INSTALLED,
                       "Dummy package starts in INSTALLED state");

    if (packages != nullptr) {
        packages->Release();
    }

    return tr.failures;
}

namespace {
// Puts a dummy entry in the output list, so a test can prove that a failed
// GetPackagesRequired() call empties the list instead of leaving old data in it.
void FillWithStaleEntry(std::vector<WPEFramework::Exchange::IPackageInstaller::Package>& packages)
{
    WPEFramework::Exchange::IPackageInstaller::Package stale {};
    stale.packageId = "stale.entry";
    stale.version = "0.0";
    packages.assign(1, stale);
}
} // namespace

uint32_t Test_PM_Impl_GetPackagesRequired()
{
    L0Test::TestResult tr;
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    using Installer = WPEFramework::Exchange::IPackageInstaller;
    std::vector<Installer::Package> packages;
    FillWithStaleEntry(packages);
    L0Test::ExpectEqU32(tr, fx.impl->GetPackagesRequired("YouTube", packages),
        ERROR_NONE, "Dependency-free packages succeed");
    L0Test::ExpectTrue(tr, packages.empty(), "Dependency-free query returns an empty list");

    Installer::FailReason failReason = Installer::FailReason::NONE;
    L0Test::ExpectEqU32(tr, fx.impl->Install("DependencyApp", nullptr, "/tmp/dependency-app.pkg", failReason),
        ERROR_NONE, "Dependent application installs");
    FillWithStaleEntry(packages);
    L0Test::ExpectEqU32(tr, fx.impl->GetPackagesRequired("DependencyApp", packages),
        ERROR_GENERAL, "A missing dependency fails the query");
    L0Test::ExpectTrue(tr, packages.empty(), "Missing dependencies return an empty list");

    L0Test::ExpectEqU32(tr, fx.impl->Install("DependencyRuntime", nullptr, "/tmp/dependency-runtime_1.pkg", failReason),
        ERROR_NONE, "A different runtime version installs");
    FillWithStaleEntry(packages);
    L0Test::ExpectEqU32(tr, fx.impl->GetPackagesRequired("DependencyApp", packages),
        ERROR_GENERAL, "An installed dependency with the wrong version does not satisfy the query");
    L0Test::ExpectTrue(tr, packages.empty(), "Wrong-version dependencies return an empty list");

    L0Test::ExpectEqU32(tr, fx.impl->Install("DependencyRuntime", nullptr, "/tmp/dependency-runtime_2.pkg", failReason),
        ERROR_NONE, "The required runtime version installs");
    FillWithStaleEntry(packages);
    L0Test::ExpectEqU32(tr, fx.impl->GetPackagesRequired("DependencyApp", packages),
        ERROR_NONE, "An exact installed dependency satisfies the query");
    L0Test::ExpectEqU32(tr, static_cast<uint32_t>(packages.size()), 1u,
        "Only the runtime is returned (stale entries removed, the app itself excluded)");
    if (1u == packages.size()) {
        const Installer::Package& package = packages[0];
        L0Test::ExpectEqStr(tr, package.packageId, "DependencyRuntime", "The runtime ID is preserved");
        L0Test::ExpectEqStr(tr, package.version, "2.0", "The exact runtime version is preserved");
        L0Test::ExpectTrue(tr, Installer::InstallState::INSTALLED == package.state, "The runtime is installed");
        L0Test::ExpectEqStr(tr, package.packageType, "runtime", "Cached dependency metadata is returned");
    }

    std::string errorReason;
    L0Test::ExpectEqU32(tr, fx.impl->Uninstall("DependencyRuntime", errorReason),
        ERROR_NONE, "The runtime uninstalls");
    FillWithStaleEntry(packages);
    L0Test::ExpectEqU32(tr, fx.impl->GetPackagesRequired("DependencyApp", packages),
        ERROR_GENERAL, "An uninstalled dependency no longer satisfies the query");
    L0Test::ExpectTrue(tr, packages.empty(), "Uninstalled dependencies return an empty list");
    return tr.failures;
}

uint32_t Test_PM_Impl_GetPackagesRequiredErrors()
{
    L0Test::TestResult tr;
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");
    using Installer = WPEFramework::Exchange::IPackageInstaller;
    std::vector<Installer::Package> packages;

    FillWithStaleEntry(packages);
    L0Test::ExpectEqU32(tr, fx.impl->GetPackagesRequired("", packages),
        ERROR_INVALID_PARAMETER, "Empty package ID is rejected");
    L0Test::ExpectTrue(tr, packages.empty(), "Empty package ID returns an empty list");
    FillWithStaleEntry(packages);
    L0Test::ExpectEqU32(tr, fx.impl->GetPackagesRequired("UnknownPackage", packages),
        ERROR_INVALID_PARAMETER, "An unknown package ID is rejected");
    L0Test::ExpectTrue(tr, packages.empty(), "Unknown package ID returns an empty list");

    Installer::FailReason failReason = Installer::FailReason::NONE;
    for (const auto& appId : { "DependencyFailApp", "InvalidDependencyApp" }) {
        L0Test::ExpectEqU32(tr, fx.impl->Install(appId,  nullptr, "/tmp/dependency-error.pkg", failReason),
            ERROR_NONE, "The test application installs");
        FillWithStaleEntry(packages);
        L0Test::ExpectEqU32(tr, fx.impl->GetPackagesRequired(appId, packages),
            ERROR_GENERAL, "Backend failures and invalid dependency identities are rejected");
        L0Test::ExpectTrue(tr, packages.empty(), "Failed dependency queries return an empty list");
    }

    std::string errorReason;
    L0Test::ExpectEqU32(tr, fx.impl->Uninstall("YouTube", errorReason), ERROR_NONE, "The root package uninstalls");
    FillWithStaleEntry(packages);
    L0Test::ExpectEqU32(tr, fx.impl->GetPackagesRequired("YouTube", packages),
        ERROR_GENERAL, "A known but uninstalled root package has no installed version to query");
    L0Test::ExpectTrue(tr, packages.empty(), "Uninstalled root package returns an empty list");
    return tr.failures;
}

uint32_t Test_PM_Impl_GetPackagesRequiredCacheUnavailable()
{
    L0Test::TestResult tr;
    auto* impl = WPEFramework::Core::Service<WPEFramework::Plugin::PackageManagerImplementation>::Create<
        WPEFramework::Plugin::PackageManagerImplementation>();
    std::vector<WPEFramework::Exchange::IPackageInstaller::Package> packages;
    FillWithStaleEntry(packages);
    L0Test::ExpectEqU32(tr, impl->GetPackagesRequired("YouTube", packages),
        WPEFramework::Core::ERROR_UNAVAILABLE, "Dependency queries fail before cache initialization");
    L0Test::ExpectTrue(tr, packages.empty(), "Unavailable cache returns an empty list");
    impl->Release();
    return tr.failures;
}

uint32_t Test_PM_Impl_SystemApplicationClassification()
{
    L0Test::TestResult tr;
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    WPEFramework::Exchange::IPackageInstaller::FailReason failReason =
        WPEFramework::Exchange::IPackageInstaller::FailReason::NONE;
    L0Test::ExpectEqU32(tr, fx.impl->Install("SystemApp", nullptr, "/tmp/system-app.pkg", failReason),
        ERROR_NONE, "System app installs");
    WPEFramework::Exchange::IPackageInstaller::IPackageIterator* packages = nullptr;
    L0Test::ExpectEqU32(tr, fx.impl->ListPackages(packages), ERROR_NONE, "ListPackages() succeeds");
    if (nullptr != packages)
    {
        WPEFramework::Exchange::IPackageInstaller::Package package;
        bool foundSystemApp = false;
        while (packages->Next(package))
        {
            if ("SystemApp" == package.packageId)
            {
                foundSystemApp = true;
                L0Test::ExpectEqStr(tr, package.packageType, "system",
                    "libpackage SYSTEM appType is exposed as system package type");
            }
        }
        L0Test::ExpectTrue(tr, foundSystemApp, "ListPackages() includes the SYSTEM app");
        packages->Release();
    }
    else
    {
        L0Test::ExpectTrue(tr, false, "ListPackages() returns an iterator");
    }

    std::string runtimeConfig;
    L0Test::ExpectEqU32(tr, fx.impl->Config("SystemApp", runtimeConfig), ERROR_NONE,
        "Config() succeeds for a system app");
    WPEFramework::Plugin::Utils::RuntimeConfigPayload payload;
    std::string error;
    std::string appType;
    bool present = false;
    L0Test::ExpectTrue(tr, payload.Parse(runtimeConfig, error)
        && payload.GetString("appType", appType, present, error)
        && present && "SYSTEM" == appType,
        "libpackage SYSTEM appType is emitted as SYSTEM in runtime config");

    return tr.failures;
}

uint32_t Test_PM_Impl_ConfigAndGetConfigForPackageEmptyLocator()
{
    L0Test::TestResult tr;
    ImplFixture fx;

    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    std::string config;
    L0Test::ExpectEqU32(tr,
                        fx.impl->Config("YouTube", config),
                        ERROR_NONE,
                        "Config() for installed dummy package returns ERROR_NONE");

    WPEFramework::Plugin::Utils::RuntimeConfigPayload payload;
    std::string error;
    bool present = false;
    L0Test::ExpectTrue(tr, payload.Parse(config, error), "Config() returns a valid JSON runtime payload");

    std::string value;
    L0Test::ExpectTrue(tr,
                       payload.GetString("appPath", value, present, error) && present && value == "/opt/YouTube",
                       "Config() payload returns expected appPath from dummy metadata");
    L0Test::ExpectTrue(tr,
                       payload.GetString("capabilities", value, present, error) && present && value == "dial-app,wan-lan,thunder,fkps",
                       "Config() payload returns expected runtime capabilities");

    std::vector<std::string> values;
    L0Test::ExpectTrue(tr,
                       payload.GetStringArray("envVariables", values, present, error) && present && values.empty(),
                       "Config() payload encodes envVariables as a JSON string array");
    L0Test::ExpectTrue(tr,
                       payload.GetStringArray("fkpsFiles", values, present, error) && present &&
                           values == std::vector<std::string>({ "file1", "file2", "file3" }),
                       "Config() payload encodes real fkpsFiles values as a JSON string array");
    L0Test::ExpectTrue(tr,
                       payload.GetStringArray("logLevels", values, present, error) && present && values.empty(),
                       "Config() payload encodes logLevels as a JSON string array");

    std::string id;
    std::string version;
    std::string cfg;
    L0Test::ExpectEqU32(tr,
                        fx.impl->GetConfigForPackage("", id, version, cfg),
                        ERROR_INVALID_SIGNATURE,
                        "GetConfigForPackage() with empty locator returns ERROR_INVALID_SIGNATURE");

    return tr.failures;
}

uint32_t Test_PM_Impl_RuntimeConfigPayloadSerialization()
{
    L0Test::TestResult tr;

    WPEFramework::Plugin::Utils::RuntimeConfigPayload canonical;
    canonical.SetString("appPath", "/opt/TestApp");
    canonical.SetStringArray("envVariables", { "HOME=/home/private", "LANG=en_US.UTF-8" });
    canonical.SetStringArray("fkpsFiles", { "/etc/test/one", "/etc/test/two" });
    canonical.SetStringArray("logLevels", { "INFO", "WARN" });
    canonical.SetUnsigned("maxUnsigned", std::numeric_limits<uint64_t>::max());

    std::string serialized;
    std::string error;
    L0Test::ExpectTrue(tr,
                       canonical.Serialize(serialized, error),
                       "RuntimeConfigPayload serializes a canonical opaque runtime payload");

    WPEFramework::Plugin::Utils::RuntimeConfigPayload decoded;
    bool present = false;
    std::vector<std::string> values;
    L0Test::ExpectTrue(tr, decoded.Parse(serialized, error), "Canonical runtime payload parses successfully");
    L0Test::ExpectTrue(tr,
                       decoded.GetStringArray("envVariables", values, present, error) && present &&
                           values == std::vector<std::string>({ "HOME=/home/private", "LANG=en_US.UTF-8" }),
                       "Canonical payload preserves envVariables array values");
    L0Test::ExpectTrue(tr,
                       decoded.GetStringArray("fkpsFiles", values, present, error) && present &&
                           values == std::vector<std::string>({ "/etc/test/one", "/etc/test/two" }),
                       "Canonical payload preserves fkpsFiles array values");
    L0Test::ExpectTrue(tr,
                       decoded.GetStringArray("logLevels", values, present, error) && present &&
                           values == std::vector<std::string>({ "INFO", "WARN" }),
                       "Canonical payload preserves logLevels array values");
    uint64_t unsignedValue = 0;
    L0Test::ExpectTrue(tr,
                       decoded.GetUnsigned("maxUnsigned", unsignedValue, present, error) && present &&
                           unsignedValue == std::numeric_limits<uint64_t>::max(),
                       "Unsigned payload values round trip through the full uint64 range");

    WPEFramework::Plugin::Utils::RuntimeConfigPayload opaque;
    L0Test::ExpectTrue(tr,
                       opaque.Parse("{\"runtimePath\":\"/old/runtime\",\"vendorExtension\":{\"enabled\":true}}", error),
                       "Opaque payload with an unknown property parses successfully");
    opaque.SetString("runtimePath", "/new/runtime");
    L0Test::ExpectTrue(tr, opaque.Serialize(serialized, error), "runtimePath mutation serializes successfully");

    WPEFramework::Core::JSON::VariantContainer object;
    L0Test::ExpectTrue(tr, object.FromString(serialized), "Mutated runtime payload remains valid JSON");
    const WPEFramework::Core::JSON::VariantContainer vendor = object["vendorExtension"].Object();
    L0Test::ExpectTrue(tr,
                       object.HasLabel("vendorExtension") && vendor.HasLabel("enabled") && vendor["enabled"].Boolean(),
                       "runtimePath mutation preserves unknown object properties");
    L0Test::ExpectTrue(tr,
                       object.HasLabel("runtimePath") && object["runtimePath"].String() == "/new/runtime",
                       "runtimePath mutation updates only the requested property");

    WPEFramework::Plugin::Utils::RuntimeConfigPayload environmentPayload;
    L0Test::ExpectTrue(tr,
                       environmentPayload.Parse("{\"envVariables\":[\"FIREBOLT_ENDPOINT=old1\",\"KEEP=value\",\"FIREBOLT_ENDPOINT=old2\"]}", error) &&
                           environmentPayload.UpsertEnvironment("FIREBOLT_ENDPOINT=new", error) &&
                           environmentPayload.GetStringArray("envVariables", values, present, error) && present &&
                           values == std::vector<std::string>({ "FIREBOLT_ENDPOINT=new", "KEEP=value" }),
                       "Environment upsert replaces duplicate definitions and preserves unrelated values");

    WPEFramework::Plugin::Utils::RuntimeConfigPayload malformed;
    L0Test::ExpectTrue(tr,
                       !malformed.Parse("{\"envVariables\":[\"VALID\"]", error),
                       "Malformed runtime payload serialization is rejected");
    L0Test::ExpectTrue(tr, !malformed.Parse("[]", error), "Non-object runtime payload is rejected");

    return tr.failures;
}

uint32_t Test_PM_Impl_RuntimeConfigPayloadBooleanTypes()
{
    L0Test::TestResult tr;
    WPEFramework::Plugin::Utils::RuntimeConfigPayload payload;

    // Test SetBoolean and GetBoolean with true value
    payload.SetBoolean("enabled", true);
    bool value = false;
    bool present = false;
    std::string error;
    L0Test::ExpectTrue(tr,
                       payload.GetBoolean("enabled", value, present, error) && present && value == true,
                       "Boolean true value round-trips correctly");

    // Test SetBoolean with false value
    payload.SetBoolean("disabled", false);
    L0Test::ExpectTrue(tr,
                       payload.GetBoolean("disabled", value, present, error) && present && value == false,
                       "Boolean false value round-trips correctly");

    // Test GetBoolean on non-existent key
    L0Test::ExpectTrue(tr,
                       payload.GetBoolean("nonexistent", value, present, error) && !present,
                       "GetBoolean returns present=false for non-existent key");

    // Test GetBoolean with type mismatch (string instead of boolean)
    payload.SetString("stringKey", "notBoolean");
    L0Test::ExpectTrue(tr,
                       !payload.GetBoolean("stringKey", value, present, error) && !error.empty(),
                       "GetBoolean returns error for non-boolean field");

    // Test GetBoolean with type mismatch (number instead of boolean)
    payload.SetInteger("numberKey", 42);
    L0Test::ExpectTrue(tr,
                       !payload.GetBoolean("numberKey", value, present, error) && !error.empty(),
                       "GetBoolean returns error for numeric field");

    // Test serialization with boolean values
    std::string serialized;
    L0Test::ExpectTrue(tr,
                       payload.Serialize(serialized, error),
                       "Payload with boolean values serializes successfully");

    WPEFramework::Plugin::Utils::RuntimeConfigPayload deserialized;
    L0Test::ExpectTrue(tr,
                       deserialized.Parse(serialized, error),
                       "Serialized payload with booleans parses successfully");
    L0Test::ExpectTrue(tr,
                       deserialized.GetBoolean("enabled", value, present, error) && present && value == true,
                       "Deserialized boolean true value is correct");

    return tr.failures;
}

uint32_t Test_PM_Impl_RuntimeConfigPayloadIntegerTypes()
{
    L0Test::TestResult tr;
    WPEFramework::Plugin::Utils::RuntimeConfigPayload payload;
    std::string error;
    bool present = false;

    // Test SetInteger and GetInteger with positive value
    payload.SetInteger("positive", 12345);
    int64_t intValue = 0;
    L0Test::ExpectTrue(tr,
                       payload.GetInteger("positive", intValue, present, error) && present && intValue == 12345,
                       "Positive integer value round-trips correctly");

    // Test SetInteger with negative value
    payload.SetInteger("negative", -9876);
    L0Test::ExpectTrue(tr,
                       payload.GetInteger("negative", intValue, present, error) && present && intValue == -9876,
                       "Negative integer value round-trips correctly");

    // Test SetInteger with zero
    payload.SetInteger("zero", 0);
    L0Test::ExpectTrue(tr,
                       payload.GetInteger("zero", intValue, present, error) && present && intValue == 0,
                       "Zero integer value round-trips correctly");

    // Test SetInteger with min and max values
    payload.SetInteger("minInt", std::numeric_limits<int64_t>::min() + 1);
    payload.SetInteger("maxInt", std::numeric_limits<int64_t>::max());
    L0Test::ExpectTrue(tr,
                       payload.GetInteger("minInt", intValue, present, error) && present && intValue == std::numeric_limits<int64_t>::min() + 1,
                       "Minimum int64_t value round-trips correctly");
    L0Test::ExpectTrue(tr,
                       payload.GetInteger("maxInt", intValue, present, error) && present && intValue == std::numeric_limits<int64_t>::max(),
                       "Maximum int64_t value round-trips correctly");

    // Test GetInteger on non-existent key
    L0Test::ExpectTrue(tr,
                       payload.GetInteger("nonexistent", intValue, present, error) && !present,
                       "GetInteger returns present=false for non-existent key");

    // Test GetInteger with type mismatch (string)
    payload.SetString("stringKey", "notAnInteger");
    L0Test::ExpectTrue(tr,
                       !payload.GetInteger("stringKey", intValue, present, error) && !error.empty(),
                       "GetInteger returns error for string field");

    // Test GetInteger with type mismatch (boolean)
    payload.SetBoolean("boolKey", true);
    L0Test::ExpectTrue(tr,
                       !payload.GetInteger("boolKey", intValue, present, error) && !error.empty(),
                       "GetInteger returns error for boolean field");

    // Test serialization with integer values
    std::string serialized;
    L0Test::ExpectTrue(tr,
                       payload.Serialize(serialized, error),
                       "Payload with integer values serializes successfully");

    WPEFramework::Plugin::Utils::RuntimeConfigPayload deserialized;
    L0Test::ExpectTrue(tr,
                       deserialized.Parse(serialized, error),
                       "Serialized payload with integers parses successfully");
    L0Test::ExpectTrue(tr,
                       deserialized.GetInteger("negative", intValue, present, error) && present && intValue == -9876,
                       "Deserialized negative integer is correct");

    return tr.failures;
}

uint32_t Test_PM_Impl_RuntimeConfigPayloadUnsignedEdgeCases()
{
    L0Test::TestResult tr;
    WPEFramework::Plugin::Utils::RuntimeConfigPayload payload;
    std::string error;
    bool present = false;

    // Test SetUnsigned with zero
    payload.SetUnsigned("zero", 0);
    uint64_t unsignedValue = 1;
    L0Test::ExpectTrue(tr,
                       payload.GetUnsigned("zero", unsignedValue, present, error) && present && unsignedValue == 0,
                       "Unsigned zero value round-trips correctly");

    // Test SetUnsigned with very large value
    const uint64_t largeValue = std::numeric_limits<uint64_t>::max() / 2;
    payload.SetUnsigned("large", largeValue);
    L0Test::ExpectTrue(tr,
                       payload.GetUnsigned("large", unsignedValue, present, error) && present && unsignedValue == largeValue,
                       "Large unsigned value round-trips correctly");

    // Test GetUnsigned rejects negative numbers
    payload.SetInteger("negative", -1);
    L0Test::ExpectTrue(tr,
                       !payload.GetUnsigned("negative", unsignedValue, present, error) && !error.empty(),
                       "GetUnsigned rejects negative integer values");

    // Test GetUnsigned with type mismatch
    payload.SetString("stringKey", "notUnsigned");
    L0Test::ExpectTrue(tr,
                       !payload.GetUnsigned("stringKey", unsignedValue, present, error) && !error.empty(),
                       "GetUnsigned returns error for string field");

    // Test GetUnsigned on non-existent key
    L0Test::ExpectTrue(tr,
                       payload.GetUnsigned("nonexistent", unsignedValue, present, error) && !present,
                       "GetUnsigned returns present=false for non-existent key");

    return tr.failures;
}

uint32_t Test_PM_Impl_RuntimeConfigPayloadAppendString()
{
    L0Test::TestResult tr;
    WPEFramework::Plugin::Utils::RuntimeConfigPayload payload;
    std::string error;
    bool present = false;

    // Test AppendString to non-existent array
    L0Test::ExpectTrue(tr,
                       payload.AppendString("newArray", "firstValue", error) && error.empty(),
                       "AppendString creates new array with first value");

    std::vector<std::string> values;
    L0Test::ExpectTrue(tr,
                       payload.GetStringArray("newArray", values, present, error) && present && values.size() == 1 && values[0] == "firstValue",
                       "AppendString creates single-element array correctly");

    // Test AppendString to existing array
    L0Test::ExpectTrue(tr,
                       payload.AppendString("newArray", "secondValue", error) && error.empty(),
                       "AppendString appends to existing array");

    L0Test::ExpectTrue(tr,
                       payload.GetStringArray("newArray", values, present, error) && present && values.size() == 2 &&
                           values[0] == "firstValue" && values[1] == "secondValue",
                       "AppendString preserves existing array elements");

    // Test AppendString with empty string
    L0Test::ExpectTrue(tr,
                       payload.AppendString("newArray", "", error) && error.empty(),
                       "AppendString handles empty strings");

    // Test AppendString to non-array field (error case)
    payload.SetString("stringField", "notAnArray");
    L0Test::ExpectTrue(tr,
                       !payload.AppendString("stringField", "value", error) && !error.empty(),
                       "AppendString returns error for non-array field");

    // Test AppendString with special characters
    const std::string specialValue = "test/path:with@special#chars";
    payload.SetStringArray("paths", {});
    L0Test::ExpectTrue(tr,
                       payload.AppendString("paths", specialValue, error) && error.empty(),
                       "AppendString handles special characters");

    L0Test::ExpectTrue(tr,
                       payload.GetStringArray("paths", values, present, error) && present && values.size() == 1 && values[0] == specialValue,
                       "AppendString preserves special characters in values");

    return tr.failures;
}

uint32_t Test_PM_Impl_RuntimeConfigPayloadUpsertEnvironmentEdgeCases()
{
    L0Test::TestResult tr;
    WPEFramework::Plugin::Utils::RuntimeConfigPayload payload;
    std::string error;
    bool present = false;

    // Test UpsertEnvironment with no equals sign
    L0Test::ExpectTrue(tr,
                       payload.UpsertEnvironment("NOVALUE", error) && error.empty(),
                       "UpsertEnvironment handles variable without value");

    std::vector<std::string> values;
    L0Test::ExpectTrue(tr,
                       payload.GetStringArray("envVariables", values, present, error) && present && values.size() == 1 && values[0] == "NOVALUE",
                       "UpsertEnvironment creates envVariables array with no-value variable");

    // Test UpsertEnvironment with equals at end
    L0Test::ExpectTrue(tr,
                       payload.UpsertEnvironment("EMPTYVAL=", error) && error.empty(),
                       "UpsertEnvironment handles empty value");

    L0Test::ExpectTrue(tr,
                       payload.GetStringArray("envVariables", values, present, error) && present && values.size() == 2,
                       "UpsertEnvironment appends empty-value variable");

    // Test UpsertEnvironment replacing existing variable
    L0Test::ExpectTrue(tr,
                       payload.UpsertEnvironment("EMPTYVAL=newvalue", error) && error.empty(),
                       "UpsertEnvironment replaces existing variable");

    L0Test::ExpectTrue(tr,
                       payload.GetStringArray("envVariables", values, present, error) && present && values.size() == 2,
                       "UpsertEnvironment maintains array size after replacement");

    bool foundReplacement = false;
    for (const auto& v : values) {
        if (v == "EMPTYVAL=newvalue") {
            foundReplacement = true;
        }
        L0Test::ExpectTrue(tr, v != "EMPTYVAL=", "Old value is removed after upsert");
    }
    L0Test::ExpectTrue(tr, foundReplacement, "New value is present after upsert");

    // Test UpsertEnvironment with multiple equals signs
    L0Test::ExpectTrue(tr,
                       payload.UpsertEnvironment("COMPLEX=value=with=equals", error) && error.empty(),
                       "UpsertEnvironment handles values with multiple equals signs");

    L0Test::ExpectTrue(tr,
                       payload.GetStringArray("envVariables", values, present, error) && present,
                       "UpsertEnvironment successfully stores complex values");

    bool foundComplex = false;
    for (const auto& v : values) {
        if (v == "COMPLEX=value=with=equals") {
            foundComplex = true;
        }
    }
    L0Test::ExpectTrue(tr, foundComplex, "Complex value with multiple equals signs is preserved");

    // Test UpsertEnvironment with non-array envVariables (error case)
    WPEFramework::Plugin::Utils::RuntimeConfigPayload badPayload;
    badPayload.SetString("envVariables", "notAnArray");
    L0Test::ExpectTrue(tr,
                       !badPayload.UpsertEnvironment("TEST=value", error) && !error.empty(),
                       "UpsertEnvironment returns error when envVariables is not an array");

    return tr.failures;
}

uint32_t Test_PM_Impl_RuntimeConfigPayloadStringArrayValidation()
{
    L0Test::TestResult tr;
    WPEFramework::Plugin::Utils::RuntimeConfigPayload payload;
    std::string error;
    bool present = false;

    // Test SetStringArray with empty array
    payload.SetStringArray("empty", {});
    std::vector<std::string> values;
    L0Test::ExpectTrue(tr,
                       payload.GetStringArray("empty", values, present, error) && present && values.empty(),
                       "SetStringArray with empty array round-trips correctly");

    // Test SetStringArray with single element
    payload.SetStringArray("single", { "oneElement" });
    L0Test::ExpectTrue(tr,
                       payload.GetStringArray("single", values, present, error) && present && values.size() == 1 && values[0] == "oneElement",
                       "SetStringArray with single element round-trips correctly");

    // Test SetStringArray with many elements
    const std::vector<std::string> manyValues = { "first", "second", "third", "fourth", "fifth" };
    payload.SetStringArray("many", manyValues);
    L0Test::ExpectTrue(tr,
                       payload.GetStringArray("many", values, present, error) && present && values == manyValues,
                       "SetStringArray with multiple elements round-trips correctly");

    // Test GetStringArray with type mismatch
    payload.SetString("stringField", "notArray");
    L0Test::ExpectTrue(tr,
                       !payload.GetStringArray("stringField", values, present, error) && !error.empty(),
                       "GetStringArray returns error for string field");

    payload.SetInteger("numberField", 42);
    L0Test::ExpectTrue(tr,
                       !payload.GetStringArray("numberField", values, present, error) && !error.empty(),
                       "GetStringArray returns error for integer field");

    // Test GetStringArray on non-existent key
    L0Test::ExpectTrue(tr,
                       payload.GetStringArray("nonexistent", values, present, error) && !present,
                       "GetStringArray returns present=false for non-existent key");

    return tr.failures;
}

uint32_t Test_PM_Impl_RuntimeConfigPayloadComplexScenarios()
{
    L0Test::TestResult tr;
    WPEFramework::Plugin::Utils::RuntimeConfigPayload payload;
    std::string error;
    bool present = false;

    // Build a complex payload with mixed types
    payload.SetString("appName", "TestApplication");
    payload.SetBoolean("autoStart", true);
    payload.SetInteger("priority", -10);
    payload.SetUnsigned("memoryLimit", 536870912); // 512 MB
    payload.SetStringArray("dependencies", { "serviceA", "serviceB", "serviceC" });

    // Serialize and deserialize
    std::string serialized;
    L0Test::ExpectTrue(tr,
                       payload.Serialize(serialized, error),
                       "Complex payload with mixed types serializes successfully");

    WPEFramework::Plugin::Utils::RuntimeConfigPayload restored;
    L0Test::ExpectTrue(tr,
                       restored.Parse(serialized, error),
                       "Serialized complex payload parses successfully");

    // Verify all fields are present and correct
    std::string strValue;
    L0Test::ExpectTrue(tr,
                       restored.GetString("appName", strValue, present, error) && present && strValue == "TestApplication",
                       "String field in complex payload is preserved");

    bool boolValue = false;
    L0Test::ExpectTrue(tr,
                       restored.GetBoolean("autoStart", boolValue, present, error) && present && boolValue == true,
                       "Boolean field in complex payload is preserved");

    int64_t intValue = 0;
    L0Test::ExpectTrue(tr,
                       restored.GetInteger("priority", intValue, present, error) && present && intValue == -10,
                       "Integer field in complex payload is preserved");

    uint64_t unsignedValue = 0;
    L0Test::ExpectTrue(tr,
                       restored.GetUnsigned("memoryLimit", unsignedValue, present, error) && present && unsignedValue == 536870912,
                       "Unsigned field in complex payload is preserved");

    std::vector<std::string> arrayValue;
    L0Test::ExpectTrue(tr,
                       restored.GetStringArray("dependencies", arrayValue, present, error) && present &&
                           arrayValue == std::vector<std::string>({ "serviceA", "serviceB", "serviceC" }),
                       "Array field in complex payload is preserved");

    // Modify one field and verify others remain unchanged
    restored.SetString("appName", "ModifiedApplication");
    std::string serialized2;
    L0Test::ExpectTrue(tr,
                       restored.Serialize(serialized2, error),
                       "Modified complex payload serializes successfully");

    WPEFramework::Plugin::Utils::RuntimeConfigPayload modified;
    L0Test::ExpectTrue(tr,
                       modified.Parse(serialized2, error),
                       "Modified complex payload parses successfully");

    L0Test::ExpectTrue(tr,
                       modified.GetString("appName", strValue, present, error) && present && strValue == "ModifiedApplication",
                       "Modified field has new value");

    L0Test::ExpectTrue(tr,
                       modified.GetUnsigned("memoryLimit", unsignedValue, present, error) && present && unsignedValue == 536870912,
                       "Other fields remain unchanged after modification");

    return tr.failures;
}
uint32_t Test_PM_Impl_PauseResumeCancelProgressRateLimitWithoutActiveDownload()
{
    L0Test::TestResult tr;
    ImplFixture fx;

    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    WPEFramework::Exchange::IPackageDownloader::ProgressInfo progress {};
    L0Test::ExpectEqU32(tr, fx.impl->Pause("1"), ERROR_GENERAL, "Pause() with no active download returns ERROR_GENERAL");
    L0Test::ExpectEqU32(tr, fx.impl->Resume("1"), ERROR_GENERAL, "Resume() with no active download returns ERROR_GENERAL");
    L0Test::ExpectEqU32(tr, fx.impl->Cancel("1"), ERROR_GENERAL, "Cancel() with no active download returns ERROR_GENERAL");
    L0Test::ExpectEqU32(tr, fx.impl->Progress("1", progress), ERROR_GENERAL, "Progress() with no active download returns ERROR_GENERAL");
    L0Test::ExpectEqU32(tr, fx.impl->RateLimit("1", 1024), ERROR_GENERAL, "RateLimit() with no active download returns ERROR_GENERAL");

    return tr.failures;
}

uint32_t Test_PM_Impl_DeleteFilePaths()
{
    L0Test::TestResult tr;
    ImplFixture fx;

    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    const std::string existing = "/tmp/packagemanager_l0_delete_me.bin";
    FILE* f = std::fopen(existing.c_str(), "wb");
    if (f != nullptr) {
        std::fwrite("ok", 1, 2, f);
        std::fclose(f);
    }

    L0Test::ExpectEqU32(tr, fx.impl->Delete(existing), ERROR_NONE, "Delete() on existing file returns ERROR_NONE");
    L0Test::ExpectEqU32(tr, fx.impl->Delete(existing), ERROR_GENERAL, "Delete() on missing file returns ERROR_GENERAL");

    return tr.failures;
}

uint32_t Test_PM_Impl_InstallAndUninstallFlowWithNotifications()
{
    L0Test::TestResult tr;
    ImplFixture fx;

    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    auto* notif = new FakeInstallerNotification();
    L0Test::ExpectEqU32(tr, fx.impl->Register(notif), ERROR_NONE, "Installer Register() returns ERROR_NONE");

    const std::string packageId = "YouTube";
    const std::string version = "100.1.24";
    std::string errorReason;
    L0Test::ExpectEqU32(tr,
                        fx.impl->Uninstall(packageId, errorReason),
                        ERROR_NONE,
                        "Uninstall() succeeds for the package loaded during cache initialization");

    WPEFramework::Exchange::IPackageInstaller::FailReason failReason = WPEFramework::Exchange::IPackageInstaller::FailReason::NONE;
    const auto installResult = fx.impl->Install(packageId, nullptr, "/tmp/fake_pkg.ipk", failReason);
    L0Test::ExpectEqU32(tr, installResult, ERROR_NONE, "Reinstall() returns ERROR_NONE with dummy package impl");
    L0Test::ExpectTrue(tr, notif->installStatusCount.load() >= 4, "Uninstall and reinstall emit installation notifications");

    WPEFramework::Exchange::IPackageInstaller::IPackageIterator* packages = nullptr;
    L0Test::ExpectEqU32(tr, fx.impl->ListPackages(packages), ERROR_NONE, "ListPackages() succeeds immediately after reinstall");
    L0Test::ExpectTrue(tr, nullptr != packages, "ListPackages() returns an iterator immediately after reinstall");
    if (nullptr != packages) {
        WPEFramework::Exchange::IPackageInstaller::Package package;
        bool foundPackage = false;
        while (packages->Next(package)) {
            if ((packageId == package.packageId) && (version == package.version)) {
                foundPackage = true;
                L0Test::ExpectEqU32(tr,
                                    package.sizeKb,
                                    31457280U,
                                    "Reinstalled package exposes dataImageSize through ListPackages() without reboot");
                break;
            }
        }
        L0Test::ExpectTrue(tr, foundPackage, "ListPackages() contains the reinstalled package");
        packages->Release();
    }

    L0Test::ExpectEqU32(tr, fx.impl->Unregister(notif), ERROR_NONE, "Installer Unregister() returns ERROR_NONE");
    notif->Release();

    return tr.failures;
}

uint32_t Test_PM_Impl_InstallNotificationUsesArtifactVersion()
{
    L0Test::TestResult tr;
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    auto* notif = new FakeInstallerNotification();
    L0Test::ExpectEqU32(tr, fx.impl->Register(notif), ERROR_NONE, "Installer Register() returns ERROR_NONE");

    WPEFramework::Exchange::IPackageInstaller::FailReason failReason =
        WPEFramework::Exchange::IPackageInstaller::FailReason::NONE;
    L0Test::ExpectEqU32(tr,
        fx.impl->Install("YouTube", nullptr, "/tmp/youtube_200.pkg", failReason),
        ERROR_NONE,
        "Install() succeeds for a different version");

    L0Test::ExpectTrue(tr, !notif->installStatuses.empty(),
        "Install() emits status notifications");
    if (!notif->installStatuses.empty()) {
        L0Test::ExpectTrue(tr,
            notif->installStatuses.front().find("\"state\":\"INSTALLING\"") != std::string::npos,
            "The first install notification reports INSTALLING");
        L0Test::ExpectTrue(tr,
            notif->installStatuses.front().find("\"version\":\"200.0.0\"") != std::string::npos,
            "The initial notification identifies the attempted artifact version");
    }

    L0Test::ExpectEqU32(tr, fx.impl->Unregister(notif), ERROR_NONE, "Installer Unregister() returns ERROR_NONE");
    notif->Release();
    return tr.failures;
}

uint32_t Test_PM_Impl_InstallCreateStorageFailureReportsInstallFailure()
{
    L0Test::TestResult tr;
    ImplFixture fx;

    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    auto* notif = new FakeInstallerNotification();
    L0Test::ExpectEqU32(tr, fx.impl->Register(notif), ERROR_NONE, "Installer Register() returns ERROR_NONE");

    fx.storage.createStorageResult = ERROR_GENERAL;

    WPEFramework::Exchange::IPackageInstaller::FailReason failReason = WPEFramework::Exchange::IPackageInstaller::FailReason::NONE;
    const std::string packageId = "StorageCreateFailApp";
    const auto installResult = fx.impl->Install(packageId, nullptr, "/tmp/storage_create_fail.pkg", failReason);
    L0Test::ExpectEqU32(tr,
                        installResult,
                        ERROR_GENERAL,
                        "Install() returns ERROR_GENERAL when CreateStorage() fails after successful package install");
    L0Test::ExpectTrue(tr, fx.storage.createStorageCalls.load() > 0, "CreateStorage() was attempted");

    WPEFramework::Exchange::IPackageInstaller::InstallState state = WPEFramework::Exchange::IPackageInstaller::InstallState::UNINSTALLED;
    L0Test::ExpectEqU32(tr,
                        fx.impl->PackageState(packageId, state),
                        ERROR_NONE,
                        "PackageState() is queryable after CreateStorage() failure");
    L0Test::ExpectTrue(tr,
                       state == WPEFramework::Exchange::IPackageInstaller::InstallState::INSTALL_FAILURE,
                       "CreateStorage() failure reports INSTALL_FAILURE state");

    L0Test::ExpectTrue(tr,
                       notif->installStatusCount.load() >= 2,
                       "Install() emits INSTALLING and final failure notification when CreateStorage() fails");
    L0Test::ExpectTrue(tr,
                       notif->lastInstallStatus.find("\"state\":\"INSTALL_FAILURE\"") != std::string::npos,
                       "Final install notification includes INSTALL_FAILURE state");
    L0Test::ExpectTrue(tr,
                       notif->lastInstallStatus.find("\"failReason\":\"PERSISTENCE_FAILURE\"") != std::string::npos,
                       "Final install notification includes PERSISTENCE_FAILURE failReason");

    L0Test::ExpectEqU32(tr, fx.impl->Unregister(notif), ERROR_NONE, "Installer Unregister() returns ERROR_NONE");
    notif->Release();

    L0Test::ExpectEqU32(tr,
        fx.impl->Install("YouTube", nullptr, "/tmp/youtube_current.pkg", failReason), ERROR_GENERAL,
        "Same-version reinstall returns ERROR_GENERAL when storage creation fails");
    WPEFramework::Exchange::IPackageInstaller::InstallState reinstallState =
        WPEFramework::Exchange::IPackageInstaller::InstallState::UNINSTALLED;
    L0Test::ExpectEqU32(tr, fx.impl->PackageState("YouTube", reinstallState), ERROR_NONE,
        "PackageState() is available after a failed same-version reinstall");
    L0Test::ExpectTrue(tr,
        reinstallState == WPEFramework::Exchange::IPackageInstaller::InstallState::INSTALL_FAILURE,
        "Rollback of a same-version reinstall is not incorrectly reported as INSTALLED");

    return tr.failures;
}

uint32_t Test_PM_Impl_UninstallDeleteStorageFailureReturnsGeneralAndUninstalledState()
{
    L0Test::TestResult tr;
    ImplFixture fx;

    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    auto* notif = new FakeInstallerNotification();
    L0Test::ExpectEqU32(tr, fx.impl->Register(notif), ERROR_NONE, "Installer Register() returns ERROR_NONE");

    WPEFramework::Exchange::IPackageInstaller::FailReason failReason = WPEFramework::Exchange::IPackageInstaller::FailReason::NONE;
    const std::string packageId = "DeleteStorageFailApp";
    L0Test::ExpectEqU32(tr,
                        fx.impl->Install(packageId, nullptr, "/tmp/delete_storage_fail.pkg", failReason),
                        ERROR_NONE,
                        "Install() succeeds before uninstall partial-success path test");

    fx.storage.deleteStorageResult = ERROR_GENERAL;

    std::string errorReason;
    const auto uninstallResult = fx.impl->Uninstall(packageId, errorReason);
    L0Test::ExpectEqU32(tr,
                        uninstallResult,
                        ERROR_NONE,
                        "Uninstall() returns ERROR_NONE when DeleteStorage() fails - package binaries removed successfully, storage cleanup is advisory (telemetry captures persistence failure)");
    L0Test::ExpectTrue(tr, fx.storage.deleteStorageCalls.load() > 0, "DeleteStorage() was attempted");

    WPEFramework::Exchange::IPackageInstaller::InstallState state = WPEFramework::Exchange::IPackageInstaller::InstallState::INSTALLED;
    L0Test::ExpectEqU32(tr,
                        fx.impl->PackageState(packageId, state),
                        ERROR_NONE,
                        "PackageState() is queryable after DeleteStorage() failure");
    L0Test::ExpectTrue(tr,
                       state == WPEFramework::Exchange::IPackageInstaller::InstallState::UNINSTALLED,
                       "DeleteStorage() failure keeps package state as UNINSTALLED (partial success semantics)");

    L0Test::ExpectTrue(tr,
                       notif->installStatusCount.load() >= 4,
                       "Install+Uninstall flow emits expected notifications including final UNINSTALLED status");
    L0Test::ExpectTrue(tr,
                       notif->lastInstallStatus.find("\"state\":\"UNINSTALLED\"") != std::string::npos,
                       "Final uninstall notification includes UNINSTALLED state");
    L0Test::ExpectTrue(tr,
                       notif->lastInstallStatus.find("\"failReason\"") == std::string::npos,
                       "Final UNINSTALLED notification does not include failReason field");

    L0Test::ExpectEqU32(tr, fx.impl->Unregister(notif), ERROR_NONE, "Installer Unregister() returns ERROR_NONE");
    notif->Release();

    return tr.failures;
}

uint32_t Test_PM_Impl_LockUnlockAndGetLockedInfo()
{
    L0Test::TestResult tr;
    ImplFixture fx;

    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    uint32_t lockId = 0;
    std::string unpackedPath;
    std::string runtimeConfig;
    WPEFramework::Exchange::IPackageHandler::ILockIterator* appMetadata = nullptr;

    L0Test::ExpectEqU32(tr,
                        fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH, lockId, unpackedPath, runtimeConfig, appMetadata),
                        ERROR_NONE,
                        "Lock() for dummy package returns ERROR_NONE");
    L0Test::ExpectTrue(tr, lockId > 0, "Lock() returns non-zero lockId");

    WPEFramework::Plugin::Utils::RuntimeConfigPayload lockPayload;
    std::string error;
    bool present = false;
    std::vector<std::string> values;
    L0Test::ExpectTrue(tr, lockPayload.Parse(runtimeConfig, error), "Lock() returns a valid JSON runtime payload");
    L0Test::ExpectTrue(tr,
                       lockPayload.GetStringArray("envVariables", values, present, error) && present,
                       "Lock() payload contains envVariables as a JSON string array");
    L0Test::ExpectTrue(tr,
                       lockPayload.GetStringArray("fkpsFiles", values, present, error) && present,
                       "Lock() payload contains fkpsFiles as a JSON string array");
    L0Test::ExpectTrue(tr,
                       lockPayload.GetStringArray("logLevels", values, present, error) && present,
                       "Lock() payload contains logLevels as a JSON string array");
    std::string payloadUnpackedPath;
    L0Test::ExpectTrue(tr,
                       lockPayload.GetString("unpackedPath", payloadUnpackedPath, present, error) && present,
                       "Lock() payload contains unpackedPath");
    L0Test::ExpectEqStr(tr, payloadUnpackedPath, unpackedPath, "Lock() payload contains the returned unpackedPath");

    const std::string lockRuntimeConfig = runtimeConfig;
    bool locked = false;
    std::string gatewayMetadataPath;
    L0Test::ExpectEqU32(tr,
                        fx.impl->GetLockedInfo("YouTube", unpackedPath, runtimeConfig, gatewayMetadataPath, locked),
                        ERROR_NONE,
                        "GetLockedInfo() returns ERROR_NONE for known package");
    L0Test::ExpectTrue(tr, locked, "GetLockedInfo() reports package as locked");
    L0Test::ExpectEqStr(tr,
                        runtimeConfig,
                        lockRuntimeConfig,
                        "GetLockedInfo() returns the opaque runtime payload created by Lock()");

    if (appMetadata != nullptr) {
        appMetadata->Release();
    }

    L0Test::ExpectEqU32(tr,
                        fx.impl->Unlock("YouTube"),
                        ERROR_NONE,
                        "Unlock() for previously locked package returns ERROR_NONE");

    L0Test::ExpectEqU32(tr,
                        fx.impl->Lock("UnknownApp", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH, lockId, unpackedPath, runtimeConfig, appMetadata),
                        ERROR_INVALID_PARAMETER,
                        "Lock() for unknown package matches develop's ERROR_INVALID_PARAMETER");

    return tr.failures;
}

uint32_t Test_PM_Impl_DownloadAndStorageInfoPaths()
{
    L0Test::TestResult tr;
    ImplFixture fx;

    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    WPEFramework::Exchange::IPackageDownloader::Options options { false, 1, 0 };
    WPEFramework::Exchange::IPackageDownloader::DownloadId downloadId {};
    L0Test::ExpectEqU32(tr,
                        fx.impl->Download("http://127.0.0.1:1/not-found", options, downloadId),
                        ERROR_NONE,
                        "Download() returns ERROR_NONE when INTERNET subsystem is active");
    L0Test::ExpectTrue(tr, !downloadId.downloadId.empty(), "Download() returns non-empty downloadId");

    uint32_t quotaKB = 0;
    uint32_t usedKB = 0;
    // The packages directory only exists on target devices, not in CI.
    struct stat storageStat {};
    const bool storagePathExists = (0 == ::stat("/media/apps/sky/packages", &storageStat));
    L0Test::ExpectEqU32(tr,
                        fx.impl->GetStorageInformation(quotaKB, usedKB),
                        storagePathExists ? ERROR_NONE : ERROR_GENERAL,
                        "GetStorageInformation() result matches storage path availability");

    return tr.failures;
}

uint32_t Test_PM_Impl_InstallInputValidationAndUnknownPaths()
{
    L0Test::TestResult tr;
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    WPEFramework::Exchange::IPackageInstaller::FailReason failReason = WPEFramework::Exchange::IPackageInstaller::FailReason::NONE;
    L0Test::ExpectEqU32(tr,
                        fx.impl->Install("AppX", nullptr, "", failReason),
                        ERROR_INVALID_SIGNATURE,
                        "Install() with empty fileLocator returns ERROR_INVALID_SIGNATURE");

    std::string reason;
    L0Test::ExpectEqU32(tr,
                        fx.impl->Uninstall("NoSuchApp", reason),
                        ERROR_INVALID_PARAMETER,
                        "Uninstall() for unknown app returns ERROR_INVALID_PARAMETER");

    std::string cfg;
    L0Test::ExpectEqU32(tr,
                        fx.impl->Config("NoSuchApp", cfg),
                        ERROR_INVALID_PARAMETER,
                        "Config() for unknown package returns ERROR_INVALID_PARAMETER");

    WPEFramework::Exchange::IPackageInstaller::InstallState state = WPEFramework::Exchange::IPackageInstaller::InstallState::UNINSTALLED;
    L0Test::ExpectEqU32(tr,
                        fx.impl->PackageState("NoSuchApp", state),
                        ERROR_INVALID_PARAMETER,
                        "PackageState() for unknown package returns ERROR_INVALID_PARAMETER");

    return tr.failures;
}

uint32_t Test_PM_Impl_GetLockedInfoAndUnlockNegativePaths()
{
    L0Test::TestResult tr;
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    std::string unpackedPath;
    std::string cfg;
    std::string gatewayMetadataPath;
    bool locked = false;

    L0Test::ExpectEqU32(tr,
                        fx.impl->GetLockedInfo("UnknownApp", unpackedPath, cfg, gatewayMetadataPath, locked),
                        ERROR_INVALID_PARAMETER,
                        "GetLockedInfo() for unknown package matches develop's ERROR_INVALID_PARAMETER");

    L0Test::ExpectEqU32(tr,
                        fx.impl->Unlock("YouTube"),
                        ERROR_GENERAL,
                        "Unlock() without prior lock on known package returns ERROR_GENERAL");

    return tr.failures;
}

uint32_t Test_PM_Impl_InitializeWithNullServiceReturnsError()
{
    L0Test::TestResult tr;
    auto* impl = WPEFramework::Core::Service<WPEFramework::Plugin::PackageManagerImplementation>::Create<
        WPEFramework::Plugin::PackageManagerImplementation>();

    L0Test::ExpectEqU32(tr,
                        impl->Initialize(nullptr),
                        ERROR_GENERAL,
                        "Initialize(nullptr) returns ERROR_GENERAL");

    impl->Release();
    return tr.failures;
}

uint32_t Test_PM_Impl_DownloadWithoutInternetReturnsUnavailable()
{
    L0Test::TestResult tr;
    ImplFixture fx;
    fx.subSystem.internetActive = false;

    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    WPEFramework::Exchange::IPackageDownloader::Options options { false, 1, 0 };
    WPEFramework::Exchange::IPackageDownloader::DownloadId downloadId {};

    L0Test::ExpectEqU32(tr,
                        fx.impl->Download("http://127.0.0.1:1/offline", options, downloadId),
                        WPEFramework::Core::ERROR_UNAVAILABLE,
                        "Download() returns ERROR_UNAVAILABLE when INTERNET subsystem is inactive");

    return tr.failures;
}

uint32_t Test_PM_Impl_GetConfigForPackageSuccessPath()
{
    L0Test::TestResult tr;
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    std::string id;
    std::string version;
    std::string cfg;

    L0Test::ExpectEqU32(tr,
                        fx.impl->GetConfigForPackage("/tmp/fake.pkg", id, version, cfg),
                        ERROR_NONE,
                        "GetConfigForPackage() with non-empty locator returns ERROR_NONE in UNIT_TEST path");
    WPEFramework::Plugin::Utils::RuntimeConfigPayload payload;
    std::string error;
    std::string ralfPkgPath;
    bool present = false;
    L0Test::ExpectTrue(tr, payload.Parse(cfg, error) &&
                       payload.GetString("ralfPkgPath", ralfPkgPath, present, error) &&
                       present && ralfPkgPath.empty(),
                       "legacy package metadata leaves the RALF mount manifest empty");

    std::string ralfCfg;
    L0Test::ExpectEqU32(tr,
                        fx.impl->GetConfigForPackage("/tmp/ralf-metadata.json", id, version, ralfCfg),
                        ERROR_NONE,
                        "GetConfigForPackage() accepts RALF package metadata");
    L0Test::ExpectTrue(tr, payload.Parse(ralfCfg, error) &&
                       payload.GetString("ralfPkgPath", ralfPkgPath, present, error) &&
                       present && ralfPkgPath == "/tmp/ralf-metadata.json",
                       "PackageManager forwards the RALF mount manifest in the JSON runtime config");

    std::vector<std::string> values;
    L0Test::ExpectTrue(tr, payload.Parse(cfg, error), "GetConfigForPackage() returns a valid JSON runtime payload");
    L0Test::ExpectTrue(tr,
                       payload.GetStringArray("envVariables", values, present, error) && present,
                       "GetConfigForPackage() payload contains envVariables as a JSON string array");
    L0Test::ExpectTrue(tr,
                       payload.GetStringArray("fkpsFiles", values, present, error) && present,
                       "GetConfigForPackage() payload contains fkpsFiles as a JSON string array");
    L0Test::ExpectTrue(tr,
                       payload.GetStringArray("logLevels", values, present, error) && present,
                       "GetConfigForPackage() payload contains logLevels as a JSON string array");

    return tr.failures;
}

uint32_t Test_PM_Impl_InstallMultipleVersions()
{
    L0Test::TestResult tr;
    using InstallState = WPEFramework::Exchange::IPackageInstaller::InstallState;
    for (const bool running : {false, true}) {
        ImplFixture fx;
        L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");
        auto* notif = new FakeInstallerNotification();
        L0Test::ExpectEqU32(tr, fx.impl->Register(notif), ERROR_NONE, "Installer Register() succeeds");
        uint32_t lockId = 0;
        std::string unpackedPath;
        std::string runtimeConfig;
        WPEFramework::Exchange::IPackageHandler::ILockIterator* appMetadata = nullptr;
        if (running) {
            L0Test::ExpectEqU32(tr,
                fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
                    lockId, unpackedPath, runtimeConfig, appMetadata), ERROR_NONE,
                "Lock() the initial version before upgrading a running app");
            if (appMetadata != nullptr) {
                appMetadata->Release();
                appMetadata = nullptr;
            }
        }

        WPEFramework::Exchange::IPackageInstaller::FailReason failReason =
            WPEFramework::Exchange::IPackageInstaller::FailReason::NONE;
        const std::string versions[] = {"200.0.0", "300.0.0"};
        const std::string locators[] = {"/tmp/youtube_200.pkg", "/tmp/youtube_300.pkg"};
        for (size_t index = 0; index < 2; ++index) {
            L0Test::ExpectEqU32(tr, fx.impl->Install("YouTube", nullptr, locators[index], failReason), ERROR_NONE,
                "Install() a new version without installation blocking");
            WPEFramework::Exchange::IPackageInstaller::IPackageIterator* packages = nullptr;
            L0Test::ExpectEqU32(tr, fx.impl->ListPackages(packages), ERROR_NONE, "ListPackages() succeeds after upgrade");
            L0Test::ExpectTrue(tr, packages != nullptr, "ListPackages() returns version records");
            if (packages != nullptr) {
                uint32_t installedCount = 0;
                uint32_t uninstalledCount = 0;
                WPEFramework::Exchange::IPackageInstaller::Package package;
                while (packages->Next(package)) {
                    if (package.packageId == "YouTube") {
                        if (package.state == InstallState::INSTALLED) {
                            ++installedCount;
                            L0Test::ExpectEqStr(tr, package.version, versions[index], "Only the requested version is installed");
                        } else {
                            L0Test::ExpectTrue(tr, package.state == InstallState::UNINSTALLED,
                                "Previous version records are UNINSTALLED");
                            ++uninstalledCount;
                        }
                    }
                }
                L0Test::ExpectEqU32(tr, installedCount, 1, "Exactly one version is INSTALLED");
                L0Test::ExpectEqU32(tr, uninstalledCount, index + 1, "All previous versions remain tracked");
                packages->Release();
            }
            std::string metadata;
            L0Test::ExpectEqU32(tr, fx.impl->GetConfigForInstalledPackage("YouTube", metadata), ERROR_NONE,
                "Installed metadata is queryable after upgrade");
            JsonObject config;
            L0Test::ExpectTrue(tr, config.FromString(metadata), "Installed metadata is valid JSON");
            L0Test::ExpectEqStr(tr, config["version"].String(), versions[index], "Installed metadata uses the latest version");
        }
        if (running) {
            bool lockedWhileRunning = false;
            std::string runningPath;
            std::string runningConfig;
            std::string runningGateway;
            L0Test::ExpectEqU32(tr, fx.impl->GetLockedInfo("YouTube", runningPath, runningConfig, runningGateway, lockedWhileRunning), ERROR_NONE,
                "GetLockedInfo() succeeds while the original version is running");
            L0Test::ExpectTrue(tr, lockedWhileRunning && runningPath == "/tmp/package-locks/YouTube/100.1.24",
                "The running app stays on the original version after upgrades");
            L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_NONE, "Unload releases the original version's lock");
        }
        L0Test::ExpectEqU32(tr,
            fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
                lockId, unpackedPath, runtimeConfig, appMetadata), ERROR_NONE, "Launch selects the installed version");
        L0Test::ExpectEqStr(tr, unpackedPath, "/tmp/package-locks/YouTube/300.0.0", "Launch uses the latest version");
        {
            WPEFramework::Plugin::Utils::RuntimeConfigPayload lockedPayload;
            std::string lockedVersion;
            std::string payloadError;
            bool versionPresent = false;
            L0Test::ExpectTrue(tr,
                lockedPayload.Parse(runtimeConfig, payloadError) &&
                lockedPayload.GetString("packageVersion", lockedVersion, versionPresent, payloadError) && versionPresent,
                "Lock() payload reports the locked packageVersion");
            L0Test::ExpectEqStr(tr, lockedVersion, "300.0.0", "Lock() payload identifies the version it locked");
        }
        if (appMetadata != nullptr) {
            appMetadata->Release();
        }
        L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_NONE, "Unlock() succeeds after launch");
        for (const auto &status : notif->installStatuses) {
            L0Test::ExpectTrue(tr, status.find("INSTALLATION_BLOCKED") == std::string::npos,
                "Install() never reports INSTALLATION_BLOCKED");
        }
        L0Test::ExpectEqU32(tr, fx.impl->Unregister(notif), ERROR_NONE, "Installer Unregister() succeeds");
        notif->Release();
    }
    return tr.failures;
}

uint32_t Test_PM_Impl_UninstallBlockedWhileLockedThenProcessedOnUnlock()
{
    L0Test::TestResult tr;
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    uint32_t lockId = 0;
    std::string unpackedPath;
    std::string runtimeConfig;
    WPEFramework::Exchange::IPackageHandler::ILockIterator* appMetadata = nullptr;

    L0Test::ExpectEqU32(tr,
        fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
            lockId, unpackedPath, runtimeConfig, appMetadata),
        ERROR_NONE,
        "Lock() existing package before uninstall-block test");

    if (appMetadata != nullptr) {
        appMetadata->Release();
        appMetadata = nullptr;
    }

    std::string errorReason;
    const auto blockedUninstall = fx.impl->Uninstall("YouTube", errorReason);
    L0Test::ExpectEqU32(tr,
        blockedUninstall,
        ERROR_GENERAL,
        "Uninstall() returns ERROR_GENERAL while package is locked (blocked uninstall)");

    WPEFramework::Exchange::IPackageInstaller::InstallState state = WPEFramework::Exchange::IPackageInstaller::InstallState::UNINSTALLED;
    L0Test::ExpectEqU32(tr,
        fx.impl->PackageState("YouTube", state),
        ERROR_NONE,
        "PackageState() remains queryable during blocked uninstall");
    L0Test::ExpectTrue(tr,
        state == WPEFramework::Exchange::IPackageInstaller::InstallState::UNINSTALL_BLOCKED,
        "State is UNINSTALL_BLOCKED while lock is held");

    L0Test::ExpectEqU32(tr,
        fx.impl->Unlock("YouTube"),
        ERROR_NONE,
        "Unlock() processes blocked uninstall");

    L0Test::ExpectEqU32(tr,
        fx.impl->PackageState("YouTube", state),
        ERROR_NONE,
        "PackageState() is queryable after blocked uninstall processing");
    L0Test::ExpectTrue(tr,
        state == WPEFramework::Exchange::IPackageInstaller::InstallState::UNINSTALLED,
        "Blocked uninstall transitions to UNINSTALLED after unlock");

    return tr.failures;
}

uint32_t Test_PM_Impl_InstallFailureReasonBranches()
{
    L0Test::TestResult tr;
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    const std::string ids[] = { "MismatchApp", "PersistFailApp", "VerifyFailApp" };

    for (size_t idx = 0; idx < 3; ++idx) {
        WPEFramework::Exchange::IPackageInstaller::FailReason failReason = WPEFramework::Exchange::IPackageInstaller::FailReason::NONE;
        const auto rc = fx.impl->Install(ids[idx], nullptr, "/tmp/failure.pkg", failReason);
        L0Test::ExpectEqU32(tr,
            rc,
            ERROR_GENERAL,
            std::string("Install() failure branch returns ERROR_GENERAL for ") + ids[idx]);

        WPEFramework::Exchange::IPackageInstaller::InstallState state = WPEFramework::Exchange::IPackageInstaller::InstallState::UNINSTALLED;
        L0Test::ExpectEqU32(tr,
            fx.impl->PackageState(ids[idx], state),
            ERROR_NONE,
            std::string("PackageState() is queryable after failed install for ") + ids[idx]);
        L0Test::ExpectTrue(tr,
            state == WPEFramework::Exchange::IPackageInstaller::InstallState::INSTALL_FAILURE,
            std::string("Failed install transitions to INSTALL_FAILURE for ") + ids[idx]);
    }

    return tr.failures;
}

uint32_t Test_PM_Impl_MetadataExtractionFailurePublishesInstallFailure()
{
    L0Test::TestResult tr;
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    auto* notif = new FakeInstallerNotification();
    L0Test::ExpectEqU32(tr, fx.impl->Register(notif), ERROR_NONE, "Installer Register() returns ERROR_NONE");

    WPEFramework::Exchange::IPackageInstaller::FailReason failReason =
        WPEFramework::Exchange::IPackageInstaller::FailReason::NONE;
    L0Test::ExpectEqU32(tr,
        fx.impl->Install("MetadataFailApp", nullptr, "/tmp/metadata_fail.pkg", failReason),
        ERROR_GENERAL,
        "Install() fails when GetFileMetadata() fails");
    L0Test::ExpectTrue(tr,
        failReason == WPEFramework::Exchange::IPackageInstaller::FailReason::INVALID_METADATA_FAILURE,
        "Metadata extraction failure reports INVALID_METADATA_FAILURE");

    WPEFramework::Exchange::IPackageInstaller::InstallState state =
        WPEFramework::Exchange::IPackageInstaller::InstallState::UNINSTALLED;
    L0Test::ExpectEqU32(tr,
        fx.impl->PackageState("MetadataFailApp", state),
        ERROR_NONE,
        "PackageState() is queryable after metadata extraction failure");
    L0Test::ExpectTrue(tr,
        state == WPEFramework::Exchange::IPackageInstaller::InstallState::INSTALL_FAILURE,
        "Fresh package records INSTALL_FAILURE after metadata extraction failure");
    L0Test::ExpectTrue(tr,
        notif->lastInstallStatus.find("\"state\":\"INSTALL_FAILURE\"") != std::string::npos,
        "Failure notification reports INSTALL_FAILURE");
    L0Test::ExpectTrue(tr,
        notif->lastInstallStatus.find("\"failReason\":\"INVALID_METADATA_FAILURE\"") != std::string::npos,
        "Failure notification reports INVALID_METADATA_FAILURE");

    uint32_t lockId = 0;
    std::string unpackedPath;
    std::string runtimeConfig;
    WPEFramework::Exchange::IPackageHandler::ILockIterator* dependencies = nullptr;
    L0Test::ExpectEqU32(tr,
        fx.impl->Lock("MetadataFailApp", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
            lockId, unpackedPath, runtimeConfig, dependencies),
        ERROR_INVALID_PARAMETER,
        "Lock() rejects a package whose metadata extraction failed");
    if (dependencies != nullptr) {
        dependencies->Release();
    }

    L0Test::ExpectEqU32(tr, fx.impl->Unregister(notif), ERROR_NONE, "Installer Unregister() returns ERROR_NONE");
    notif->Release();
    return tr.failures;
}

uint32_t Test_PM_Impl_RejectedUpgradePublishesFailureAndKeepsInstalled()
{
    L0Test::TestResult tr;
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    auto* notif = new FakeInstallerNotification();
    L0Test::ExpectEqU32(tr, fx.impl->Register(notif), ERROR_NONE, "Installer Register() returns ERROR_NONE");

    using InstallState = WPEFramework::Exchange::IPackageInstaller::InstallState;
    WPEFramework::Exchange::IPackageInstaller::FailReason failReason =
        WPEFramework::Exchange::IPackageInstaller::FailReason::NONE;
    const std::string packageId = "UpgradeRejectApp";

    L0Test::ExpectEqU32(tr,
        fx.impl->Install(packageId, nullptr, "/tmp/reject_1.pkg", failReason),
        ERROR_NONE,
        "Initial install of UpgradeRejectApp succeeds");

    // Immediate upgrade rejected by the backend.
    L0Test::ExpectEqU32(tr,
        fx.impl->Install(packageId, nullptr, "/tmp/reject_2.pkg", failReason),
        ERROR_GENERAL,
        "Rejected upgrade returns ERROR_GENERAL");

    InstallState state = InstallState::UNINSTALLED;
    L0Test::ExpectEqU32(tr, fx.impl->PackageState(packageId, state), ERROR_NONE,
        "PackageState() is queryable after rejected upgrade");
    L0Test::ExpectTrue(tr, state == InstallState::INSTALLED,
        "Rejected upgrade keeps the prior installation INSTALLED");

    std::string runtimeConfig;
    L0Test::ExpectEqU32(tr, fx.impl->Config(packageId, runtimeConfig), ERROR_NONE,
        "Config() still succeeds for the preserved installation");

    L0Test::ExpectTrue(tr,
        notif->lastInstallStatus.find("\"state\":\"INSTALL_FAILURE\"") != std::string::npos,
        "Rejected upgrade publishes INSTALL_FAILURE");
    L0Test::ExpectTrue(tr,
        notif->lastInstallStatus.find("\"version\":\"2.0.0\"") != std::string::npos,
        "Rejected upgrade notification identifies the attempted version");
    L0Test::ExpectTrue(tr,
        notif->lastInstallStatus.find("\"failReason\":\"PACKAGE_MISMATCH_FAILURE\"") != std::string::npos,
        "Rejected upgrade notification includes the failReason");

    uint32_t lockId = 0;
    std::string unpackedPath;
    WPEFramework::Exchange::IPackageHandler::ILockIterator* appMetadata = nullptr;
    L0Test::ExpectEqU32(tr,
        fx.impl->Lock(packageId, WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
            lockId, unpackedPath, runtimeConfig, appMetadata),
        ERROR_NONE,
        "Lock() succeeds before a rejected upgrade");
    if (appMetadata != nullptr) {
        appMetadata->Release();
        appMetadata = nullptr;
    }

    L0Test::ExpectEqU32(tr,
        fx.impl->Install(packageId, nullptr, "/tmp/reject_2.pkg", failReason),
        ERROR_GENERAL,
        "Upgrade is attempted and rejected immediately while locked");

    L0Test::ExpectEqU32(tr, fx.impl->PackageState(packageId, state), ERROR_NONE,
        "PackageState() is queryable after rejection while locked");
    L0Test::ExpectTrue(tr, state == InstallState::INSTALLED,
        "Rejection while locked keeps the prior installation INSTALLED");
    L0Test::ExpectTrue(tr,
        notif->lastInstallStatus.find("\"state\":\"INSTALL_FAILURE\"") != std::string::npos,
        "Rejection while locked immediately publishes INSTALL_FAILURE");
    L0Test::ExpectTrue(tr,
        notif->lastInstallStatus.find("\"version\":\"2.0.0\"") != std::string::npos,
        "Rejection while locked identifies the attempted version");

    const uint32_t notificationCount = notif->installStatusCount.load();
    L0Test::ExpectEqU32(tr, fx.impl->Unlock(packageId), ERROR_NONE,
        "Unlock() releases the original version after a rejected upgrade");
    L0Test::ExpectEqU32(tr, notif->installStatusCount.load(), notificationCount,
        "Unlock() does not retry the rejected upgrade");

    L0Test::ExpectEqU32(tr, fx.impl->Unregister(notif), ERROR_NONE, "Installer Unregister() returns ERROR_NONE");
    notif->Release();
    return tr.failures;
}

uint32_t Test_PM_Impl_UninstallAfterRejectedUpgradeReportsUninstalled()
{
    L0Test::TestResult tr;
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    using InstallState = WPEFramework::Exchange::IPackageInstaller::InstallState;
    WPEFramework::Exchange::IPackageInstaller::FailReason failReason =
        WPEFramework::Exchange::IPackageInstaller::FailReason::NONE;
    const std::string packageId = "UpgradeRejectApp";

    L0Test::ExpectEqU32(tr,
        fx.impl->Install(packageId, nullptr, "/tmp/reject_1.pkg", failReason),
        ERROR_NONE,
        "Initial install of UpgradeRejectApp 1.0.0 succeeds");
    L0Test::ExpectEqU32(tr,
        fx.impl->Install(packageId, nullptr, "/tmp/reject_2.pkg", failReason),
        ERROR_GENERAL,
        "Upgrade to 2.0.0 is rejected");

    std::string errorReason;
    L0Test::ExpectEqU32(tr, fx.impl->Uninstall(packageId, errorReason), ERROR_NONE,
        "Uninstall() of 1.0.0 succeeds after the rejected upgrade");

    InstallState state = InstallState::INSTALL_FAILURE;
    L0Test::ExpectEqU32(tr, fx.impl->PackageState(packageId, state), ERROR_NONE,
        "PackageState() is queryable after uninstall");
    L0Test::ExpectTrue(tr, state == InstallState::UNINSTALLED,
        "PackageState() reports UNINSTALLED, not the historical INSTALL_FAILURE");

    return tr.failures;
}

uint32_t Test_PM_Impl_GetConfigListForInstalledPackages()
{
    L0Test::TestResult tr;
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    std::string config;
    L0Test::ExpectEqU32(tr,
        fx.impl->GetConfigListForInstalledPackages("dial", config),
        ERROR_NONE,
        "GetConfigListForInstalledPackages() returns ERROR_NONE for filter 'dial'");
    L0Test::ExpectTrue(tr, !config.empty(), "GetConfigListForInstalledPackages() config is non-empty on success");
    JsonObject dialConfig;
    const bool parsed = dialConfig.FromString(config);
    L0Test::ExpectTrue(tr, parsed, "DIAL package config is valid JSON");
    if (parsed) {
        L0Test::ExpectEqStr(tr, dialConfig["packageId"].String(), std::string("YouTube"),
            "DIAL package config contains the matching package ID");
        L0Test::ExpectEqStr(tr, dialConfig["version"].String(), std::string("100.1.24"),
            "DIAL package config contains the matching package version");
    }

    config.clear();
    L0Test::ExpectEqU32(tr,
        fx.impl->GetConfigListForInstalledPackages("unsupported-filter", config),
        ERROR_GENERAL,
        "GetConfigListForInstalledPackages() returns ERROR_GENERAL for an unmatched filter");
    L0Test::ExpectTrue(tr, config.empty(), "GetConfigListForInstalledPackages() config remains empty on failure");

    return tr.failures;
}
uint32_t Test_PM_Impl_GetConfigForInstalledPackage()
{
    L0Test::TestResult tr;
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    std::string config;
    L0Test::ExpectEqU32(tr,
        fx.impl->GetConfigForInstalledPackage("YouTube", config),
        ERROR_NONE,
        "GetConfigForInstalledPackage() passes the current installed version to the backend");
    JsonObject installedConfig;
    const bool parsed = installedConfig.FromString(config);
    L0Test::ExpectTrue(tr, parsed, "Installed package metadata is valid JSON");
    if (parsed) {
        L0Test::ExpectEqStr(tr, installedConfig["version"].String(), std::string("100.1.24"),
            "Installed package metadata uses the current cached version");
    }

    config.clear();
    L0Test::ExpectEqU32(tr,
        fx.impl->GetConfigForInstalledPackage("SomePackageId", config),
        ERROR_GENERAL,
        "GetConfigForInstalledPackage() returns ERROR_GENERAL for non-existent package");

    std::string errorReason;
    L0Test::ExpectEqU32(tr, fx.impl->Uninstall("YouTube", errorReason), ERROR_NONE,
        "Uninstall() succeeds before querying a historical version");
    config.clear();
    L0Test::ExpectEqU32(tr, fx.impl->GetConfigForInstalledPackage("YouTube", config), ERROR_GENERAL,
        "Installed metadata queries do not fall back to an UNINSTALLED version");

    return tr.failures;
}

uint32_t Test_PM_Impl_GetRunningApplicationsUsingPackageSuccess()
{
    L0Test::TestResult tr;
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    std::string applicationIds;
    L0Test::ExpectEqU32(tr,
        fx.impl->GetRunningApplicationsUsingPackage("YouTube", applicationIds),
        ERROR_NONE,
        "GetRunningApplicationsUsingPackage() returns ERROR_NONE");
    L0Test::ExpectEqStr(tr,
        applicationIds,
        "[\"YouTube\"]",
        "GetRunningApplicationsUsingPackage() serializes the ids as a JSON array string");

    return tr.failures;
}

uint32_t Test_PM_Impl_GetRunningApplicationsUsingPackageBackendFailure()
{
    L0Test::TestResult tr;
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    std::string applicationIds;
    L0Test::ExpectEqU32(tr,
        fx.impl->GetRunningApplicationsUsingPackage("StatusFailApp", applicationIds),
        ERROR_GENERAL,
        "GetRunningApplicationsUsingPackage() maps a backend failure to ERROR_GENERAL");

    return tr.failures;
}

uint32_t Test_PM_Impl_GetRunningApplicationsUsingPackageCacheUnavailable()
{
    L0Test::TestResult tr;

    // No Initialize(): packageImpl stays null until the cache initialization runs,
    // so CHECK_CACHE rejects the call. Deinitialize is skipped deliberately - with
    // no Initialize there is no downloader thread or service to tear down.
    auto* impl = WPEFramework::Core::Service<WPEFramework::Plugin::PackageManagerImplementation>::Create<
        WPEFramework::Plugin::PackageManagerImplementation>();
    std::string applicationIds;
    L0Test::ExpectEqU32(tr,
        impl->GetRunningApplicationsUsingPackage("YouTube", applicationIds),
        WPEFramework::Core::ERROR_UNAVAILABLE,
        "GetRunningApplicationsUsingPackage() before cache initialization returns ERROR_UNAVAILABLE");
    impl->Release();

    return tr.failures;
}

// ---------------------------------------------------------------------------
// RDKEMW-28030: applicationLifecycle payload member and shared helpers
// ---------------------------------------------------------------------------

namespace {

const char* const kLifecycleBlock =
    "{\"supportedNonActiveStates\":[\"paused\",\"suspended\"],"
    "\"maxSuspendedSystemMemory\":\"16M\",\"maxTimeToSuspendMemoryState\":10,"
    "\"vendorFuture\":{\"cpuThreshold\":1}}";

struct LifecycleFixtureDir {
    std::string path;

    LifecycleFixtureDir()
    {
        char tmpl[] = "/tmp/pm_l0_lifecycle_XXXXXX";
        const char* created = mkdtemp(tmpl);
        path = (created != nullptr) ? created : "/tmp";
    }

    ~LifecycleFixtureDir()
    {
        if (path != "/tmp") {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }

    std::string Write(const std::string& name, const std::string& contents) const
    {
        const std::string file = path + "/" + name;
        std::ofstream out(file);
        out << contents;
        return file;
    }

    // Writes a libpackage-style package list that references the given metadata files.
    std::string WritePackageList(const std::string& name, const std::vector<std::string>& metadataPaths) const
    {
        std::string list = "{\"packages\":[";
        for (size_t i = 0; i < metadataPaths.size(); ++i) {
            list += (i == 0 ? "" : ",");
            list += "{\"pkgMountPath\":\"" + path + "/rootfs" + std::to_string(i) + "\",\"pkgMetaDataPath\":\"" + metadataPaths[i] + "\"}";
        }
        list += "]}";
        return Write(name, list);
    }
};

std::string MetadataJson(const std::string& id, const std::string& packageType, const std::string& configurationMembers)
{
    return "{\"id\":\"" + id + "\",\"version\":\"100.1.24\",\"packageType\":\"" + packageType +
        "\",\"configuration\":{" + configurationMembers + "}}";
}

struct RalfPkgPathEnv {
    explicit RalfPkgPathEnv(const std::string& value) { setenv("PACKAGEMANAGER_TEST_RALF_PKG_PATH", value.c_str(), 1); }
    ~RalfPkgPathEnv() { unsetenv("PACKAGEMANAGER_TEST_RALF_PKG_PATH"); }
};

// Locks the dummy package, returns Lock() and GetLockedInfo() payloads, then unlocks it.
void LockDummyPackage(L0Test::TestResult& tr, std::string& lockPayload, std::string& lockedInfoPayload)
{
    ImplFixture fx;
    L0Test::ExpectEqU32(tr, fx.Initialize(), ERROR_NONE, "Initialize() succeeds");

    uint32_t lockId = 0;
    std::string unpackedPath;
    WPEFramework::Exchange::IPackageHandler::ILockIterator* appMetadata = nullptr;
    L0Test::ExpectEqU32(tr,
                        fx.impl->Lock("YouTube", WPEFramework::Exchange::IPackageHandler::LockReason::LAUNCH,
                                      lockId, unpackedPath, lockPayload, appMetadata),
                        ERROR_NONE,
                        "Lock() returns ERROR_NONE regardless of lifecycle metadata");
    if (appMetadata != nullptr) {
        appMetadata->Release();
    }

    std::string gatewayMetadataPath;
    bool locked = false;
    L0Test::ExpectEqU32(tr,
                        fx.impl->GetLockedInfo("YouTube", unpackedPath, lockedInfoPayload, gatewayMetadataPath, locked),
                        ERROR_NONE,
                        "GetLockedInfo() returns ERROR_NONE");
    L0Test::ExpectTrue(tr, locked, "GetLockedInfo() reports the package as locked");
    L0Test::ExpectEqU32(tr, fx.impl->Unlock("YouTube"), ERROR_NONE, "Unlock() returns ERROR_NONE");
}

bool PayloadMembersEqualExcept(const std::string& lhs, const std::string& rhs, const std::vector<std::string>& ignored)
{
    WPEFramework::Core::JSON::VariantContainer a;
    WPEFramework::Core::JSON::VariantContainer b;
    if (!a.FromString(lhs) || !b.FromString(rhs)) {
        return false;
    }
    auto ignoredLabel = [&ignored](const std::string& label) {
        return std::find(ignored.begin(), ignored.end(), label) != ignored.end();
    };
    for (const WPEFramework::Core::JSON::VariantContainer* side : { &a, &b }) {
        const WPEFramework::Core::JSON::VariantContainer& other = (side == &a) ? b : a;
        auto it = side->Variants();
        while (it.Next()) {
            const std::string label = it.Label();
            if (ignoredLabel(label)) {
                continue;
            }
            if (!other.HasLabel(label.c_str())) {
                return false;
            }
            WPEFramework::Core::JSON::VariantContainer mineWrapper;
            WPEFramework::Core::JSON::VariantContainer theirsWrapper;
            mineWrapper[label.c_str()] = it.Current();
            theirsWrapper[label.c_str()] = other[label.c_str()];
            std::string mine;
            std::string theirs;
            mineWrapper.ToString(mine);
            theirsWrapper.ToString(theirs);
            if (mine != theirs) {
                return false;
            }
        }
    }
    return true;
}

bool PayloadHasLifecycle(const std::string& payloadText, std::string& lifecycle)
{
    WPEFramework::Plugin::Utils::RuntimeConfigPayload payload;
    std::string error;
    bool present = false;
    return payload.Parse(payloadText, error) && payload.GetObject("applicationLifecycle", lifecycle, present, error) && present;
}

} // namespace

uint32_t Test_PM_Impl_RuntimeConfigPayloadObjectAccessors()
{
    L0Test::TestResult tr;
    std::string error;
    std::string serialized;
    bool present = true;

    WPEFramework::Plugin::Utils::RuntimeConfigPayload payload;
    L0Test::ExpectTrue(tr, payload.Parse("{\"appPath\":\"/opt/app\"}", error), "Base payload parses");
    L0Test::ExpectTrue(tr, payload.SetObject("applicationLifecycle", kLifecycleBlock, error), "SetObject() accepts a JSON object");
    L0Test::ExpectTrue(tr, payload.Serialize(serialized, error), "Payload with nested object serializes");

    WPEFramework::Plugin::Utils::RuntimeConfigPayload decoded;
    std::string object;
    L0Test::ExpectTrue(tr, decoded.Parse(serialized, error), "Serialized payload parses");
    L0Test::ExpectTrue(tr, decoded.GetObject("applicationLifecycle", object, present, error) && present,
                       "GetObject() returns the nested object");
    WPEFramework::Core::JSON::VariantContainer lifecycle;
    L0Test::ExpectTrue(tr, lifecycle.FromString(object), "Returned object is valid JSON");
    L0Test::ExpectTrue(tr, lifecycle.HasLabel("vendorFuture") && lifecycle["vendorFuture"].Object().HasLabel("cpuThreshold"),
                       "Nested unknown members survive the round trip");
    L0Test::ExpectEqStr(tr, lifecycle["maxSuspendedSystemMemory"].String(), "16M", "String members survive the round trip");
    std::string appPath;
    L0Test::ExpectTrue(tr, decoded.GetString("appPath", appPath, present, error) && present && appPath == "/opt/app",
                       "Other payload members are preserved");

    std::string before;
    L0Test::ExpectTrue(tr, payload.Serialize(before, error), "Payload serializes before invalid SetObject()");
    L0Test::ExpectTrue(tr, !payload.SetObject("applicationLifecycle", "[1,2]", error), "SetObject() rejects a JSON array");
    L0Test::ExpectTrue(tr, !payload.SetObject("applicationLifecycle", "{not json", error), "SetObject() rejects invalid JSON");
    L0Test::ExpectTrue(tr, !payload.SetObject("applicationLifecycle", "", error), "SetObject() rejects empty input");
    std::string after;
    L0Test::ExpectTrue(tr, payload.Serialize(after, error), "Payload serializes after invalid SetObject()");
    L0Test::ExpectEqStr(tr, after, before, "Rejected SetObject() leaves the payload unchanged");

    L0Test::ExpectTrue(tr, decoded.GetObject("missing", object, present, error) && !present,
                       "GetObject() on a missing key reports present=false");
    L0Test::ExpectTrue(tr, !decoded.GetObject("appPath", object, present, error) && present,
                       "GetObject() on a non-object member fails");

    return tr.failures;
}

uint32_t Test_PM_Impl_ParseMemorySize()
{
    L0Test::TestResult tr;
    uint64_t bytes = 0;

    L0Test::ExpectTrue(tr, Utils::ParseMemorySize("16M", bytes) && bytes == 16777216ULL, "\"16M\" is 16777216 bytes");
    L0Test::ExpectTrue(tr, Utils::ParseMemorySize("100B", bytes) && bytes == 100ULL, "\"100B\" is 100 bytes");
    L0Test::ExpectTrue(tr, Utils::ParseMemorySize("1g", bytes) && bytes == 1073741824ULL, "\"1g\" is 1073741824 bytes");
    L0Test::ExpectTrue(tr, Utils::ParseMemorySize("512KB", bytes) && bytes == 524288ULL, "\"512KB\" is 524288 bytes");
    L0Test::ExpectTrue(tr, Utils::ParseMemorySize("2mb", bytes) && bytes == 2097152ULL, "\"2mb\" is 2097152 bytes");
    L0Test::ExpectTrue(tr, Utils::ParseMemorySize("4096", bytes) && bytes == 4096ULL, "Plain number is bytes");

    bytes = 7;
    L0Test::ExpectTrue(tr, !Utils::ParseMemorySize("16X", bytes), "Unknown suffix is rejected");
    L0Test::ExpectTrue(tr, !Utils::ParseMemorySize("", bytes), "Empty input is rejected");
    L0Test::ExpectTrue(tr, !Utils::ParseMemorySize("M", bytes), "Missing digits are rejected");
    L0Test::ExpectTrue(tr, !Utils::ParseMemorySize("16MBx", bytes), "Trailing characters are rejected");
    L0Test::ExpectTrue(tr, !Utils::ParseMemorySize("16BB", bytes), "Double byte suffix is rejected");
    L0Test::ExpectTrue(tr, !Utils::ParseMemorySize("-1M", bytes), "Negative values are rejected");
    L0Test::ExpectTrue(tr, !Utils::ParseMemorySize("99999999999999999999", bytes), "Overflowing numbers are rejected");
    L0Test::ExpectTrue(tr, !Utils::ParseMemorySize("17179869184G", bytes), "Overflowing multiplication is rejected");
    L0Test::ExpectTrue(tr, bytes == 7, "Rejected input leaves the output unchanged");

    return tr.failures;
}

uint32_t Test_PM_Impl_LockAddsApplicationLifecycle()
{
    L0Test::TestResult tr;

    std::string baselinePayload;
    std::string baselineLockedInfo;
    LockDummyPackage(tr, baselinePayload, baselineLockedInfo);
    std::string lifecycle;
    L0Test::ExpectTrue(tr, !PayloadHasLifecycle(baselinePayload, lifecycle),
                       "Without ralfPkgPath the payload has no applicationLifecycle");

    LifecycleFixtureDir dir;
    const std::string runtimeMeta = dir.Write("runtime.json",
        MetadataJson("com.rdk.runtime", "runtime", "\"urn:rdk:config:application-lifecycle\":{\"supportedNonActiveStates\":[]}"));
    const std::string appMeta = dir.Write("app.json",
        MetadataJson("YouTube", "application",
                     std::string("\"urn:rdk:config:memory\":{\"system\":\"256M\"},\"urn:rdk:config:application-lifecycle\":") + kLifecycleBlock));
    const std::string ralfPkgPath = dir.WritePackageList("full_list.json", { runtimeMeta, appMeta });
    RalfPkgPathEnv env(ralfPkgPath);

    std::string lockPayload;
    std::string lockedInfoPayload;
    LockDummyPackage(tr, lockPayload, lockedInfoPayload);

    L0Test::ExpectTrue(tr, PayloadHasLifecycle(lockPayload, lifecycle), "Lock() payload contains applicationLifecycle");
    WPEFramework::Core::JSON::VariantContainer block;
    L0Test::ExpectTrue(tr, block.FromString(lifecycle), "applicationLifecycle is a JSON object");
    L0Test::ExpectEqStr(tr, block["maxSuspendedSystemMemory"].String(), "16M", "maxSuspendedSystemMemory is copied unchanged");
    L0Test::ExpectEqStr(tr, block["maxTimeToSuspendMemoryState"].Value(), "10", "maxTimeToSuspendMemoryState is copied unchanged");
    L0Test::ExpectTrue(tr, block["supportedNonActiveStates"].Array().Length() == 2,
                       "The application's states are used, not the runtime dependency's");
    L0Test::ExpectTrue(tr, block.HasLabel("vendorFuture") && block["vendorFuture"].Object().HasLabel("cpuThreshold"),
                       "Unknown lifecycle members are preserved");

    std::string lockedLifecycle;
    L0Test::ExpectTrue(tr, PayloadHasLifecycle(lockedInfoPayload, lockedLifecycle) && lockedLifecycle == lifecycle,
                       "GetLockedInfo() returns the same applicationLifecycle");
    L0Test::ExpectTrue(tr, PayloadMembersEqualExcept(lockPayload, baselinePayload, { "applicationLifecycle", "ralfPkgPath" }),
                       "Every other payload member is unchanged");

    return tr.failures;
}

uint32_t Test_PM_Impl_LockWithoutApplicationLifecycle()
{
    L0Test::TestResult tr;
    LifecycleFixtureDir dir;

    struct Case {
        const char* name;
        std::string ralfPkgPath;
    };
    const std::vector<Case> cases = {
        { "metadata without the lifecycle block",
          dir.WritePackageList("noblock_list.json", { dir.Write("noblock.json", MetadataJson("YouTube", "application", "\"urn:rdk:config:memory\":{\"system\":\"256M\"}")) }) },
        { "lifecycle block that is not an object",
          dir.WritePackageList("notobject_list.json", { dir.Write("notobject.json", MetadataJson("YouTube", "application", "\"urn:rdk:config:application-lifecycle\":[\"paused\"]")) }) },
        { "malformed metadata file",
          dir.WritePackageList("malformed_list.json", { dir.Write("malformed.json", "{\"id\":\"YouTube\",\"configuration\":") }) },
        { "metadata whose id does not match",
          dir.WritePackageList("other_list.json", { dir.Write("other.json", MetadataJson("OtherApp", "application", std::string("\"urn:rdk:config:application-lifecycle\":") + kLifecycleBlock)) }) },
        { "metadata file that does not exist",
          dir.WritePackageList("missing_meta_list.json", { dir.path + "/does-not-exist.json" }) },
        { "package list that does not exist",
          dir.path + "/missing_metadata.json" },
        { "malformed package list",
          dir.Write("badlist.json", "{\"packages\":{}}") },
    };

    for (const Case& c : cases) {
        RalfPkgPathEnv env(c.ralfPkgPath);
        std::string lockPayload;
        std::string lockedInfoPayload;
        LockDummyPackage(tr, lockPayload, lockedInfoPayload);

        std::string lifecycle;
        L0Test::ExpectTrue(tr, !PayloadHasLifecycle(lockPayload, lifecycle),
                           std::string("Lock() payload omits applicationLifecycle for ") + c.name);
        L0Test::ExpectTrue(tr, !PayloadHasLifecycle(lockedInfoPayload, lifecycle),
                           std::string("GetLockedInfo() payload omits applicationLifecycle for ") + c.name);
        WPEFramework::Plugin::Utils::RuntimeConfigPayload payload;
        std::string error;
        std::string ralfPkgPath;
        bool present = false;
        L0Test::ExpectTrue(tr, payload.Parse(lockPayload, error) && payload.GetString("ralfPkgPath", ralfPkgPath, present, error) &&
                               present && ralfPkgPath == c.ralfPkgPath,
                           std::string("Payload still reports ralfPkgPath for ") + c.name);
    }

    return tr.failures;
}
