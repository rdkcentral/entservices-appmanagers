/**
 * If not stated otherwise in this file or this component's LICENSE
 * file the following copyright and licenses apply:
 *
 * Copyright 2024 RDK Management
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 **/

/**
 * @file LifecycleManager_ImplementationTests.cpp
 *
 * L0 tests for LifecycleManagerImplementation covering:
 *   - Register / Unregister (ILifecycleManager::INotification)
 *   - Register / Unregister (ILifecycleManagerState::INotification)
 *   - GetLoadedApps (empty, with apps, verbose/non-verbose)
 *   - IsAppLoaded
 *   - SendIntentToActiveApp (unknown app, non-ACTIVE, ACTIVE app)
 *   - AppReady (unknown, known)
 *   - StateChangeComplete
 *   - CloseApp (unknown appId, USER_EXIT)
 *   - Configure (null service)
 *   - onRippleEvent (no-op)
 *   - Dispatch event routing
 *   LCM-016 to LCM-069
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <list>
#include <mutex>
#include <string>
#include <thread>

#include "LifecycleManagerImplementation.h"
#include "ApplicationContext.h"
#include "State.h"
#include "LifecycleManagerServiceMock.h"
#include "common/L0Expect.hpp"
#include "common/L0TestTypes.hpp"

// ─────────────────────────────────────────────────────────────────────────────
// Test helper: friend class for accessing private members
// ─────────────────────────────────────────────────────────────────────────────

namespace WPEFramework {
namespace Plugin {

/**
 * @brief Accesses LifecycleManagerImplementation private members via UNIT_TEST friend.
 *
 * Must be in WPEFramework::Plugin namespace to match the friend declaration
 * 'friend class LifecycleManagerImplementationTest' in LifecycleManagerImplementation.h,
 * which injects the name into the enclosing WPEFramework::Plugin namespace.
 */
class LifecycleManagerImplementationTest {
public:
    using EventNames = LifecycleManagerImplementation::EventNames;
    static constexpr EventNames LIFECYCLE_MANAGER_EVENT_APPSTATECHANGED =
        LifecycleManagerImplementation::LIFECYCLE_MANAGER_EVENT_APPSTATECHANGED;

    static std::list<std::shared_ptr<LifecycleManagerImplementation::AppStateNotificationRegistration>>&
    getNotifications(LifecycleManagerImplementation& impl)
    {
        return impl.mLifecycleManagerNotification;
    }

    static std::list<std::shared_ptr<LifecycleManagerImplementation::LifecycleStateNotificationRegistration>>&
    getStateNotifications(LifecycleManagerImplementation& impl)
    {
        return impl.mLifecycleManagerStateNotification;
    }

    static std::list<std::shared_ptr<ApplicationContext>>&
    getLoadedApps(LifecycleManagerImplementation& impl)
    {
        return impl.mLoadedApplications;
    }

    static size_t getPendingRespawnCount(LifecycleManagerImplementation& impl)
    {
        return impl.mPendingRespawns.size();
    }

    static Exchange::ILifecycleManager::LifecycleState getPendingRespawnTargetState(
        LifecycleManagerImplementation& impl,
        const std::string& appInstanceId)
    {
        return impl.mPendingRespawns.at(appInstanceId).mLaunchParams.mTargetState;
    }

    /**
     * @brief Direct synchronous call to the private Dispatch method.
     */
    static void callDispatch(
        LifecycleManagerImplementation& impl,
        EventNames event,
        const Core::JSON::VariantContainer& params)
    {
        impl.Dispatch(event, params);
    }

    static void queueEvent(
        LifecycleManagerImplementation& impl,
        EventNames event,
        const Core::JSON::VariantContainer& params)
    {
        impl.dispatchEvent(event, params);
    }
};

/**
 * @brief Concrete LifecycleManagerImplementation for unit tests.
 *
 * LifecycleManagerImplementation is abstract — AddRef()/Release() are pure virtual
 * (inherited from Core::IReferenceCounted; BEGIN_INTERFACE_MAP only provides
 * QueryInterface). This subclass supplies no-op stubs so tests can stack-instantiate
 * the class directly without Core::Service<>.
 */
class ConcreteLifecycleManagerImpl : public LifecycleManagerImplementation {
public:
    uint32_t AddRef() const override
    {
        std::lock_guard<std::mutex> lock(_jobLock);
        ++_pendingJobs;
        return Core::ERROR_NONE;
    }

    uint32_t Release() const override
    {
        {
            std::lock_guard<std::mutex> lock(_jobLock);
            /* Guard against underflow: _pendingJobs is unsigned, so an unpaired
             * Release() would wrap it and make WaitForPendingJobs() block until
             * its timeout instead of reporting the real problem. */
            if (0U < _pendingJobs) {
                --_pendingJobs;
            } else {
                _unbalancedReleases = true;
            }
        }
        _jobCompletion.notify_all();
        return Core::ERROR_NONE;
    }

    bool WaitForPendingJobs() const
    {
        std::unique_lock<std::mutex> lock(_jobLock);
        const bool drained = _jobCompletion.wait_for(lock, std::chrono::seconds(5), [this] {
            return 0U == _pendingJobs;
        });
        return drained && !_unbalancedReleases;
    }

private:
    mutable std::mutex _jobLock;
    mutable std::condition_variable _jobCompletion;
    mutable uint32_t _pendingJobs { 0 };
    mutable bool _unbalancedReleases { false };
};

class RespawnTrackingLifecycleManagerImpl : public LifecycleManagerImplementation {
public:
    int killCallCount = 0;
    int setTargetStateCallCount = 0;
    int spawnCallCount = 0;
    std::string killedAppInstanceId;
    std::string pausedAppInstanceId;
    std::string pausedLaunchIntent;
    std::string spawnedAppId;
    std::string spawnedRuntimeConfigPayload;
    Exchange::ILifecycleManager::LifecycleState spawnedTargetState =
        Exchange::ILifecycleManager::LifecycleState::UNLOADED;
    Exchange::ILifecycleManager::LifecycleState requestedTargetState =
        Exchange::ILifecycleManager::LifecycleState::UNLOADED;
    Core::hresult setTargetStateResult = Core::ERROR_NONE;

    uint32_t AddRef() const override { return Core::ERROR_NONE; }
    uint32_t Release() const override { return Core::ERROR_NONE; }

    Core::hresult KillApp(const std::string& appInstanceId, std::string& errorReason, bool& success) override
    {
        ++killCallCount;
        killedAppInstanceId = appInstanceId;
        errorReason.clear();
        success = true;
        return Core::ERROR_NONE;
    }

    Core::hresult SetTargetAppState(
        const std::string& appInstanceId,
        const Exchange::ILifecycleManager::LifecycleState targetLifecycleState,
        const std::string& launchIntent) override
    {
        ++setTargetStateCallCount;
        pausedAppInstanceId = appInstanceId;
        requestedTargetState = targetLifecycleState;
        pausedLaunchIntent = launchIntent;
        return setTargetStateResult;
    }

    Core::hresult SpawnApp(const std::string& appId,
                           const std::string& launchIntent,
                           const Exchange::ILifecycleManager::LifecycleState targetLifecycleState,
                           const std::string& runtimeConfigPayload,
                           const std::string& launchArgs,
                           std::string& appInstanceId,
                           std::string& errorReason,
                           bool& success) override
    {
        ++spawnCallCount;
        spawnedAppId = appId;
        spawnedRuntimeConfigPayload = runtimeConfigPayload;
        spawnedTargetState = targetLifecycleState;
        appInstanceId = "respawned-instance";
        errorReason.clear();
        success = true;
        static_cast<void>(launchIntent);
        static_cast<void>(runtimeConfigPayload);
        static_cast<void>(launchArgs);
        return Core::ERROR_NONE;
    }
};
} // namespace Plugin
} // namespace WPEFramework

// Convenience aliases at global scope so test functions need no namespace prefix.
using LifecycleManagerImplementationTest = WPEFramework::Plugin::LifecycleManagerImplementationTest;
using ConcreteLifecycleManagerImpl       = WPEFramework::Plugin::ConcreteLifecycleManagerImpl;
using RespawnTrackingLifecycleManagerImpl = WPEFramework::Plugin::RespawnTrackingLifecycleManagerImpl;
// ─────────────────────────────────────────────────────────────────────────────
// Constructor initialises empty lists
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_ConstructorInitialisesEmptyLists()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    L0Test::ExpectTrue(tr,
        LifecycleManagerImplementationTest::getNotifications(impl).empty(),
        "mLifecycleManagerNotification is empty after construction");
    L0Test::ExpectTrue(tr,
        LifecycleManagerImplementationTest::getStateNotifications(impl).empty(),
        "mLifecycleManagerStateNotification is empty after construction");
    L0Test::ExpectTrue(tr,
        LifecycleManagerImplementationTest::getLoadedApps(impl).empty(),
        "mLoadedApplications is empty after construction");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Register (ILifecycleManager) adds notification
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_RegisterILcmNotification()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;
    L0Test::FakeLcmNotification* notification = new L0Test::FakeLcmNotification();

    WPEFramework::Core::hresult result = impl.Register(
        static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(notification));

    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "Register(INotification) returns ERROR_NONE");
    L0Test::ExpectEqU32(tr,
        static_cast<uint32_t>(LifecycleManagerImplementationTest::getNotifications(impl).size()),
        1u,
        "Notification list has 1 entry after Register");

    impl.Unregister(static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(notification));
    notification->Release();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Register (ILifecycleManager) does not add duplicate
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_RegisterILcmNotificationDuplicate()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;
    L0Test::FakeLcmNotification* notification = new L0Test::FakeLcmNotification();

    impl.Register(static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(notification));
    impl.Register(static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(notification));

    L0Test::ExpectEqU32(tr,
        static_cast<uint32_t>(LifecycleManagerImplementationTest::getNotifications(impl).size()),
        1u,
        "Duplicate Register does not add second entry");

    impl.Unregister(static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(notification));
    notification->Release();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Unregister (ILifecycleManager) removes notification
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_UnregisterILcmNotification()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;
    L0Test::FakeLcmNotification* notification = new L0Test::FakeLcmNotification();

    impl.Register(static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(notification));
    WPEFramework::Core::hresult result = impl.Unregister(
        static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(notification));

    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "Unregister returns ERROR_NONE");
    L0Test::ExpectTrue(tr,
        LifecycleManagerImplementationTest::getNotifications(impl).empty(),
        "Notification list is empty after Unregister");
    notification->Release();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Unregister (ILifecycleManager) returns ERROR_GENERAL for unknown
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_UnregisterILcmNotificationUnknown()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;
    L0Test::FakeLcmNotification* unknown = new L0Test::FakeLcmNotification();

    WPEFramework::Core::hresult result = impl.Unregister(
        static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(unknown));

    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_GENERAL,
        "Unregister unknown notification returns ERROR_GENERAL");

    unknown->Release();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Register (ILifecycleManagerState) adds state notification
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_RegisterILcmStateNotification()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;
    L0Test::FakeLcmStateNotification* notification = new L0Test::FakeLcmStateNotification();

    WPEFramework::Core::hresult result = impl.Register(
        static_cast<WPEFramework::Exchange::ILifecycleManagerState::INotification*>(notification));

    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "Register(ILifecycleManagerState::INotification*) returns ERROR_NONE");
    L0Test::ExpectEqU32(tr,
        static_cast<uint32_t>(LifecycleManagerImplementationTest::getStateNotifications(impl).size()),
        1u,
        "State notification list has 1 entry after Register");

    impl.Unregister(static_cast<WPEFramework::Exchange::ILifecycleManagerState::INotification*>(notification));
    notification->Release();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Register (ILifecycleManagerState) does not add duplicate
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_RegisterILcmStateNotificationDuplicate()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;
    L0Test::FakeLcmStateNotification* notification = new L0Test::FakeLcmStateNotification();

    impl.Register(static_cast<WPEFramework::Exchange::ILifecycleManagerState::INotification*>(notification));
    impl.Register(static_cast<WPEFramework::Exchange::ILifecycleManagerState::INotification*>(notification));

    L0Test::ExpectEqU32(tr,
        static_cast<uint32_t>(LifecycleManagerImplementationTest::getStateNotifications(impl).size()),
        1u,
        "Duplicate state Register does not add second entry");

    impl.Unregister(static_cast<WPEFramework::Exchange::ILifecycleManagerState::INotification*>(notification));
    notification->Release();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Unregister (ILifecycleManagerState) removes notification
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_UnregisterILcmStateNotification()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;
    L0Test::FakeLcmStateNotification* notification = new L0Test::FakeLcmStateNotification();

    impl.Register(static_cast<WPEFramework::Exchange::ILifecycleManagerState::INotification*>(notification));
    WPEFramework::Core::hresult result = impl.Unregister(
        static_cast<WPEFramework::Exchange::ILifecycleManagerState::INotification*>(notification));

    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "Unregister state notification returns ERROR_NONE");
    L0Test::ExpectTrue(tr,
        LifecycleManagerImplementationTest::getStateNotifications(impl).empty(),
        "State notification list is empty after Unregister");
    notification->Release();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Unregister (ILifecycleManagerState) ERROR_GENERAL for unknown
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_UnregisterILcmStateNotificationUnknown()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;
    L0Test::FakeLcmStateNotification* unknown = new L0Test::FakeLcmStateNotification();

    WPEFramework::Core::hresult result = impl.Unregister(
        static_cast<WPEFramework::Exchange::ILifecycleManagerState::INotification*>(unknown));

    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_GENERAL,
        "Unregister unknown state notification returns ERROR_GENERAL");

    unknown->Release();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// GetLoadedApps returns empty array when no apps loaded
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_GetLoadedAppsEmpty()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;
    std::string apps;

    WPEFramework::Core::hresult result = impl.GetLoadedApps(false, apps);
    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "GetLoadedApps returns ERROR_NONE");
    L0Test::ExpectEqStr(tr, apps, "[]",
        "GetLoadedApps returns '[]' when no apps loaded");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// GetLoadedApps returns all loaded applications
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_GetLoadedAppsWithApps()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    // Inject two contexts directly
    auto ctx1 = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.app1");
    auto ctx2 = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.app2");
    std::string id1 = "inst-001";
    std::string id2 = "inst-002";
    ctx1->setAppInstanceId(id1);
    ctx2->setAppInstanceId(id2);
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx1);
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx2);

    std::string apps;
    WPEFramework::Core::hresult result = impl.GetLoadedApps(false, apps);
    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "GetLoadedApps returns ERROR_NONE");
    L0Test::ExpectTrue(tr, apps.find("com.test.app1") != std::string::npos,
        "Result contains appId 'com.test.app1'");
    L0Test::ExpectTrue(tr, apps.find("com.test.app2") != std::string::npos,
        "Result contains appId 'com.test.app2'");

    // Clean up (shared_ptr handles memory automatically)
    LifecycleManagerImplementationTest::getLoadedApps(impl).clear();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// GetLoadedApps non-verbose omits runtimeStats
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_GetLoadedAppsNonVerboseOmitsRuntimeStats()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    auto ctx = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.verbose");
    std::string instId = "inst-verbose-001";
    ctx->setAppInstanceId(instId);
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx);

    std::string apps;
    impl.GetLoadedApps(false, apps);
    L0Test::ExpectTrue(tr, apps.find("runtimeStats") == std::string::npos,
        "Non-verbose GetLoadedApps does not include runtimeStats");

    LifecycleManagerImplementationTest::getLoadedApps(impl).clear();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// IsAppLoaded returns true for existing app
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_IsAppLoadedTrue()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    auto ctx = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.loaded");
    std::string inst = "inst-loaded-001";
    ctx->setAppInstanceId(inst);
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx);

    bool loaded = false;
    WPEFramework::Core::hresult result = impl.IsAppLoaded("com.test.loaded", loaded);
    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "IsAppLoaded returns ERROR_NONE");
    L0Test::ExpectTrue(tr, loaded, "IsAppLoaded returns true for existing app");

    LifecycleManagerImplementationTest::getLoadedApps(impl).clear();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// IsAppLoaded returns false for unknown app
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_IsAppLoadedFalse()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    bool loaded = true; // pre-set to true to verify it is set to false
    WPEFramework::Core::hresult result = impl.IsAppLoaded("com.unknown.app", loaded);
    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "IsAppLoaded returns ERROR_NONE for unknown app");
    L0Test::ExpectTrue(tr, !loaded, "IsAppLoaded sets loaded=false for unknown app");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// SendIntentToActiveApp returns ERROR_GENERAL for unknown app
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_SendIntentToActiveAppUnknownApp()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    std::string errorReason;
    bool success = true;
    WPEFramework::Core::hresult result = impl.SendIntentToActiveApp(
        "unknown-inst-id", "deeplink://home", errorReason, success);

    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_GENERAL,
        "SendIntentToActiveApp returns ERROR_GENERAL for unknown appInstanceId");
    L0Test::ExpectTrue(tr, !success,
        "success flag is false for unknown appInstanceId");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// SendIntentToActiveApp queues the intent for a non-ACTIVE app.
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_SendIntentToActiveAppNonActive()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    // The default initial state is UNLOADED.
    auto ctx = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.paused");
    std::string inst = "inst-paused-001";
    ctx->setAppInstanceId(inst);
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx);

    std::string errorReason;
    bool success = true;
    WPEFramework::Core::hresult result = impl.SendIntentToActiveApp(
        "inst-paused-001", "deeplink://home", errorReason, success);

    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "SendIntentToActiveApp accepts a non-ACTIVE app");
    L0Test::ExpectTrue(tr, success,
        "success flag is true when the intent is queued");
    L0Test::ExpectTrue(tr, errorReason.empty(),
        "errorReason is empty when the intent is queued");
    L0Test::ExpectTrue(tr, impl.WaitForPendingJobs(),
        "SendIntentToActiveApp job completes before fixture teardown");

    LifecycleManagerImplementationTest::getLoadedApps(impl).clear();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// AppReady returns ERROR_GENERAL for unknown appId
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_AppReadyUnknownAppId()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    WPEFramework::Core::hresult result = impl.AppReady("com.unknown.app");
    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_GENERAL,
        "AppReady returns ERROR_GENERAL for unknown appId");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// AppReady returns ERROR_NONE for known appId
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_AppReadyKnownAppId()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    auto ctx = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.ready");
    std::string inst = "inst-ready-001";
    ctx->setAppInstanceId(inst);
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx);

    WPEFramework::Core::hresult result = impl.AppReady("com.test.ready");
    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "AppReady returns ERROR_NONE for known appId");

    LifecycleManagerImplementationTest::getLoadedApps(impl).clear();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// StateChangeComplete always returns ERROR_NONE
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_StateChangeCompleteAlwaysReturnsErrorNone()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    WPEFramework::Core::hresult result = impl.StateChangeComplete("any.app", 1, true);
    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "StateChangeComplete returns ERROR_NONE (success=true)");

    result = impl.StateChangeComplete("any.app", 2, false);
    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "StateChangeComplete returns ERROR_NONE (success=false)");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// CloseApp returns ERROR_GENERAL for unknown appId
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_CloseAppUnknownAppId()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    WPEFramework::Core::hresult result = impl.CloseApp(
        "com.unknown.app",
        WPEFramework::Exchange::ILifecycleManagerState::AppCloseReason::USER_EXIT);

    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_GENERAL,
        "CloseApp returns ERROR_GENERAL for unknown appId");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Configure returns ERROR_NONE when service is null
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_ConfigureWithNullService()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    uint32_t result = impl.Configure(nullptr);
    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "Configure(nullptr) returns ERROR_NONE");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// onRippleEvent is a no-op (no crash)
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_OnRippleEventIsNoOp()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;
    // JsonObject in the LifecycleManager source maps to WPEFramework::Core::JSON::VariantContainer
    WPEFramework::Core::JSON::VariantContainer data;

    bool noThrow = true;
    try {
        // onRippleEvent is a public virtual method exposed via IEventHandler
        impl.onRippleEvent(std::string("test"), data);
    } catch (...) {
        noThrow = false;
    }
    L0Test::ExpectTrue(tr, noThrow, "onRippleEvent does not throw");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Dispatch APPSTATECHANGED calls all ILifecycleManager notifications
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_DispatchAppStateChangedCallsLcmNotifications()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    L0Test::FakeLcmNotification* notif1 = new L0Test::FakeLcmNotification();
    L0Test::FakeLcmNotification* notif2 = new L0Test::FakeLcmNotification();

    impl.Register(static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(notif1));
    impl.Register(static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(notif2));

    // Build event payload
    WPEFramework::Core::JSON::VariantContainer params;
    params["appId"] = "com.test.app";
    params["appInstanceId"] = "inst-001";
    params["oldLifecycleState"] = static_cast<uint32_t>(
        WPEFramework::Exchange::ILifecycleManager::LifecycleState::PAUSED);
    params["newLifecycleState"] = static_cast<uint32_t>(
        WPEFramework::Exchange::ILifecycleManager::LifecycleState::ACTIVE);
    params["navigationIntent"] = "home";
    params["errorReason"] = "";

    // Dispatch synchronously via the private method through the friend class
    LifecycleManagerImplementationTest::callDispatch(
        impl,
        LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_APPSTATECHANGED,
        params);

    L0Test::ExpectTrue(tr, impl.WaitForPendingJobs(),
        "Queued APPSTATECHANGED jobs finish before assertions");
    L0Test::ExpectTrue(tr, notif1->onAppStateChangedCount.load() >= 1u,
        "First notification received OnAppStateChanged callback");
    L0Test::ExpectTrue(tr, notif2->onAppStateChangedCount.load() >= 1u,
        "Second notification received OnAppStateChanged callback");

    impl.Unregister(static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(notif1));
    impl.Unregister(static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(notif2));
    notif1->Release();
    notif2->Release();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Dispatch APPSTATECHANGED calls all ILifecycleManagerState notifications
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_DispatchAppStateChangedCallsStateNotifications()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    L0Test::FakeLcmStateNotification* sn1 = new L0Test::FakeLcmStateNotification();
    L0Test::FakeLcmStateNotification* sn2 = new L0Test::FakeLcmStateNotification();

    impl.Register(static_cast<WPEFramework::Exchange::ILifecycleManagerState::INotification*>(sn1));
    impl.Register(static_cast<WPEFramework::Exchange::ILifecycleManagerState::INotification*>(sn2));

    WPEFramework::Core::JSON::VariantContainer params;
    params["appId"] = "com.test.state";
    params["appInstanceId"] = "inst-state-001";
    params["oldLifecycleState"] = static_cast<uint32_t>(
        WPEFramework::Exchange::ILifecycleManager::LifecycleState::PAUSED);
    params["newLifecycleState"] = static_cast<uint32_t>(
        WPEFramework::Exchange::ILifecycleManager::LifecycleState::ACTIVE);
    params["navigationIntent"] = "deeplink://home";
    params["errorReason"] = "";

    LifecycleManagerImplementationTest::callDispatch(
        impl,
        LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_APPSTATECHANGED,
        params);

    L0Test::ExpectTrue(tr, impl.WaitForPendingJobs(),
        "Queued APPSTATECHANGED lifecycle jobs finish before assertions");
    L0Test::ExpectTrue(tr, sn1->onStateChangedCount.load() >= 1u,
        "First state notification received OnAppLifecycleStateChanged");
    L0Test::ExpectTrue(tr, sn2->onStateChangedCount.load() >= 1u,
        "Second state notification received OnAppLifecycleStateChanged");

    impl.Unregister(static_cast<WPEFramework::Exchange::ILifecycleManagerState::INotification*>(sn1));
    impl.Unregister(static_cast<WPEFramework::Exchange::ILifecycleManagerState::INotification*>(sn2));
    sn1->Release();
    sn2->Release();

    return tr.failures;
}

uint32_t Test_Impl_QueuedLifecycleEventsPreserveOrder()
{
    L0Test::TestResult tr;
    ConcreteLifecycleManagerImpl impl;
    auto* notification = new L0Test::FakeLcmStateNotification();
    impl.Register(static_cast<WPEFramework::Exchange::ILifecycleManagerState::INotification*>(notification));

    WPEFramework::Core::JSON::VariantContainer params;
    params["appId"] = "com.test.order";
    params["appInstanceId"] = "instance-order";
    params["navigationIntent"] = "";
    params["errorReason"] = "";

    params["oldLifecycleState"] = static_cast<uint32_t>(WPEFramework::Exchange::ILifecycleManager::INITIALIZING);
    params["newLifecycleState"] = static_cast<uint32_t>(WPEFramework::Exchange::ILifecycleManager::PAUSED);
    LifecycleManagerImplementationTest::queueEvent(impl,
        LifecycleManagerImplementationTest::LIFECYCLE_MANAGER_EVENT_APPSTATECHANGED, params);

    params["oldLifecycleState"] = static_cast<uint32_t>(WPEFramework::Exchange::ILifecycleManager::PAUSED);
    params["newLifecycleState"] = static_cast<uint32_t>(WPEFramework::Exchange::ILifecycleManager::ACTIVE);
    LifecycleManagerImplementationTest::queueEvent(impl,
        LifecycleManagerImplementationTest::LIFECYCLE_MANAGER_EVENT_APPSTATECHANGED, params);

    L0Test::ExpectTrue(tr, impl.WaitForPendingJobs(), "Queued lifecycle dispatch completes");
    L0Test::ExpectEqU32(tr, notification->onStateChangedCount.load(), 2U,
        "Both lifecycle transitions are delivered");
    if (2U == notification->transitions.size()) {
        L0Test::ExpectTrue(tr,
            notification->transitions[0].first == WPEFramework::Exchange::ILifecycleManager::INITIALIZING &&
            notification->transitions[0].second == WPEFramework::Exchange::ILifecycleManager::PAUSED &&
            notification->transitions[1].first == WPEFramework::Exchange::ILifecycleManager::PAUSED &&
            notification->transitions[1].second == WPEFramework::Exchange::ILifecycleManager::ACTIVE,
            "INITIALIZING to PAUSED is delivered before PAUSED to ACTIVE");
    }

    impl.Unregister(static_cast<WPEFramework::Exchange::ILifecycleManagerState::INotification*>(notification));
    notification->Release();
    return tr.failures;
}
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_DispatchOnFailureCallsLcmNotification()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;
    L0Test::FakeLcmNotification* notif = new L0Test::FakeLcmNotification();

    impl.Register(static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(notif));

    WPEFramework::Core::JSON::VariantContainer params;
    params["appId"] = "com.test.fail";
    params["appInstanceId"] = "inst-fail-001";
    params["oldLifecycleState"] = static_cast<uint32_t>(
        WPEFramework::Exchange::ILifecycleManager::LifecycleState::ACTIVE);
    params["newLifecycleState"] = static_cast<uint32_t>(
        WPEFramework::Exchange::ILifecycleManager::LifecycleState::UNLOADED);
    params["errorReason"] = "container_crashed";
    params["navigationIntent"] = "";

    LifecycleManagerImplementationTest::callDispatch(
        impl,
        LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_ONFAILURE,
        params);

    L0Test::ExpectTrue(tr, impl.WaitForPendingJobs(),
        "Queued ONFAILURE jobs finish before assertions");
    L0Test::ExpectTrue(tr, notif->onAppStateChangedCount.load() >= 1u,
        "OnAppStateChanged called on ONFAILURE dispatch");

    impl.Unregister(static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(notif));
    notif->Release();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Dispatch unknown event logs warning and does not crash
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_DispatchUnknownEventDoesNotCrash()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    WPEFramework::Core::JSON::VariantContainer params;
    params["appId"] = "com.test.unknown";
    params["appInstanceId"] = "";
    params["oldLifecycleState"] = 0u;
    params["newLifecycleState"] = 0u;
    params["errorReason"] = "";
    params["navigationIntent"] = "";

    bool noThrow = true;
    try {
        // Use a cast to satisfy the EventNames enum; 99 is an unknown value
        LifecycleManagerImplementationTest::callDispatch(
            impl,
            static_cast<LifecycleManagerImplementationTest::EventNames>(99),
            params);
    } catch (...) {
        noThrow = false;
    }
    L0Test::ExpectTrue(tr, noThrow, "Dispatch unknown event does not throw");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// LCM-070 / LCM-071 / LCM-072 / getContext lookups
// (tested indirectly via IsAppLoaded and other APIs that call getContext)
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_GetContextByAppInstanceId()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    auto ctx = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.ctx");
    std::string inst = "inst-ctx-001";
    ctx->setAppInstanceId(inst);
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx);

    // IsAppLoaded uses getContext("", appId); verify via appId lookup
    bool loaded = false;
    impl.IsAppLoaded("com.test.ctx", loaded);
    L0Test::ExpectTrue(tr, loaded, "getContext finds app by appId");

    // SendIntentToActiveApp uses getContext(appInstanceId, "") for instance ID lookup
    std::string errorReason;
    bool success = false;
    WPEFramework::Core::hresult result = impl.SendIntentToActiveApp(
        "inst-ctx-001", "deeplink://test", errorReason, success);
    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "getContext finds the app by appInstanceId and queues its intent");
    L0Test::ExpectTrue(tr, success,
        "success is true when getContext finds the app by appInstanceId");
    L0Test::ExpectTrue(tr, impl.WaitForPendingJobs(),
        "appInstanceId intent job completes before fixture teardown");

    LifecycleManagerImplementationTest::getLoadedApps(impl).clear();

    return tr.failures;
}

uint32_t Test_Impl_GetContextReturnsNullForEmptyIds()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    // Both appId and appInstanceId empty → getContext should return nullptr
    bool loaded = true;
    impl.IsAppLoaded("", loaded);
    L0Test::ExpectTrue(tr, !loaded,
        "getContext with empty appId returns nullptr (loaded=false)");

    return tr.failures;
}

uint32_t Test_Impl_GetContextReturnsNullForNoMatch()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    bool loaded = true;
    impl.IsAppLoaded("com.no.match", loaded);
    L0Test::ExpectTrue(tr, !loaded,
        "getContext returns null when no match found");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Dispatch RUNTIME event with unknown name does not crash
// handleRuntimeManagerEvent silently ignores unrecognised event names.
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_DispatchRuntimeEventDoesNotCrash()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    WPEFramework::Core::JSON::VariantContainer params;
    params["appId"]             = std::string("");
    params["appInstanceId"]     = std::string("");
    params["name"]              = std::string("unknownRuntimeEvent");
    params["oldLifecycleState"] = static_cast<uint32_t>(0);
    params["newLifecycleState"] = static_cast<uint32_t>(0);
    params["errorReason"]       = std::string("");
    params["navigationIntent"]  = std::string("");

    bool noThrow = true;
    try {
        LifecycleManagerImplementationTest::callDispatch(
            impl,
            LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_RUNTIME,
            params);
    } catch (...) {
        noThrow = false;
    }
    L0Test::ExpectTrue(tr, noThrow,
        "Dispatch RUNTIME event with unknown event name does not throw");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Dispatch WINDOW event with unknown name does not crash
// handleWindowManagerEvent silently ignores unrecognised event names.
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_DispatchWindowEventDoesNotCrash()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    WPEFramework::Core::JSON::VariantContainer params;
    params["appId"]             = std::string("");
    params["appInstanceId"]     = std::string("");
    params["name"]              = std::string("unknownWindowEvent");
    params["oldLifecycleState"] = static_cast<uint32_t>(0);
    params["newLifecycleState"] = static_cast<uint32_t>(0);
    params["errorReason"]       = std::string("");
    params["navigationIntent"]  = std::string("");

    bool noThrow = true;
    try {
        LifecycleManagerImplementationTest::callDispatch(
            impl,
            LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_WINDOW,
            params);
    } catch (...) {
        noThrow = false;
    }
    L0Test::ExpectTrue(tr, noThrow,
        "Dispatch WINDOW event with unknown event name does not throw");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// SetTargetAppState returns ERROR_GENERAL for unknown appInstanceId
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_SetTargetAppStateUnknownInstance()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    WPEFramework::Core::hresult result = impl.SetTargetAppState(
        "unknown-instance-id",
        WPEFramework::Exchange::ILifecycleManager::LifecycleState::ACTIVE,
        "");

    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_GENERAL,
        "SetTargetAppState returns ERROR_GENERAL for unknown appInstanceId");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// UnloadApp returns ERROR_GENERAL for unknown appInstanceId
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_UnloadAppUnknownInstance()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    std::string errorReason;
    bool success = true;
    WPEFramework::Core::hresult result = impl.UnloadApp(
        "unknown-instance-id", errorReason, success);

    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_GENERAL,
        "UnloadApp returns ERROR_GENERAL for unknown appInstanceId");
    L0Test::ExpectTrue(tr, !success,
        "UnloadApp sets success=false for unknown appInstanceId");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// KillApp returns ERROR_GENERAL for unknown appInstanceId
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_KillAppUnknownInstance()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    std::string errorReason;
    bool success = true;
    WPEFramework::Core::hresult result = impl.KillApp(
        "unknown-instance-id", errorReason, success);

    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_GENERAL,
        "KillApp returns ERROR_GENERAL for unknown appInstanceId");
    L0Test::ExpectTrue(tr, !success,
        "KillApp sets success=false for unknown appInstanceId");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// GetLoadedApps verbose=true enters runtimeStats block
// Since Configure() was not called, getRuntimeManagerHandler() returns nullptr,
// so the inner handler block (lines 215-226) is safely skipped.
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_GetLoadedAppsVerboseNoRuntimeHandler()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    auto ctx = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.verbose");
    std::string inst = "inst-verbose-001";
    ctx->setAppInstanceId(inst);
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx);

    std::string apps;
    WPEFramework::Core::hresult result = impl.GetLoadedApps(true, apps);

    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "GetLoadedApps(verbose=true) returns ERROR_NONE");
    L0Test::ExpectTrue(tr, apps.find("com.test.verbose") != std::string::npos,
        "verbose result still contains the appId");

    LifecycleManagerImplementationTest::getLoadedApps(impl).clear();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// SendIntentToActiveApp returns ERROR_NONE for an ACTIVE app
// The app lifecycle state is set to ACTIVE via ActiveState.
// IWorkerPool is available through L0BootstrapGuard so dispatchEvent is safe.
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_SendIntentToActiveAppActiveApp()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    auto ctx = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.active");
    std::string inst = "inst-active-001";
    ctx->setAppInstanceId(inst);
    // Transition the context to ACTIVE by installing an ActiveState.
    delete static_cast<WPEFramework::Plugin::State*>(ctx->getState());
    ctx->setState(new WPEFramework::Plugin::ActiveState(ctx.get()));
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx);

    std::string errorReason;
    bool success = false;
    WPEFramework::Core::hresult result = impl.SendIntentToActiveApp(
        "inst-active-001", "deeplink://home", errorReason, success);

    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "SendIntentToActiveApp returns ERROR_NONE for ACTIVE app");
    L0Test::ExpectTrue(tr, errorReason.empty(),
        "errorReason is empty for ACTIVE app");

    L0Test::ExpectTrue(tr, impl.WaitForPendingJobs(),
        "active-app intent job completes before fixture teardown");

    LifecycleManagerImplementationTest::getLoadedApps(impl).clear();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Dispatch APPSTATECHANGED with UNLOADED state removes app from list
// The context with the matching appInstanceId must be in mLoadedApplications.
// After dispatch, handleStateChangeEvent deletes and erases it.
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_DispatchAppStateChangedUnloadedRemovesApp()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    auto ctx = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.unload");
    std::string inst = "inst-unload-001";
    ctx->setAppInstanceId(inst);
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx);

    L0Test::ExpectEqU32(tr,
        static_cast<uint32_t>(LifecycleManagerImplementationTest::getLoadedApps(impl).size()),
        1u,
        "one app in loaded list before dispatch");

    WPEFramework::Core::JSON::VariantContainer params;
    params["appId"]             = std::string("com.test.unload");
    params["appInstanceId"]     = std::string("inst-unload-001");
    params["oldLifecycleState"] = static_cast<uint32_t>(
        WPEFramework::Exchange::ILifecycleManager::LifecycleState::ACTIVE);
    params["newLifecycleState"] = static_cast<uint32_t>(
        WPEFramework::Exchange::ILifecycleManager::LifecycleState::UNLOADED);
    params["navigationIntent"]  = std::string("");
    params["errorReason"]       = std::string("");

    // callDispatch exercises handleStateChangeEvent synchronously (no worker pool).
    LifecycleManagerImplementationTest::callDispatch(
        impl,
        LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_APPSTATECHANGED,
        params);

    // handleStateChangeEvent must have deleted and erased the context pointer.
    L0Test::ExpectTrue(tr,
        LifecycleManagerImplementationTest::getLoadedApps(impl).empty(),
        "app removed from mLoadedApplications after UNLOADED state change");

    return tr.failures;
}

uint32_t Test_Impl_CloseAppKillAndRunDefersRespawnUntilUnloaded()
{
    L0Test::TestResult tr;

    RespawnTrackingLifecycleManagerImpl impl;

    auto ctx = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.respawn");
    std::string inst = "inst-respawn-001";
    std::string appId = "com.test.respawn";
    std::string launchIntent = "intent://respawn";
    std::string launchArgs = "--restart";
    const std::string runtimeConfigPayload =
        R"({"envVariables":["EXISTING=value"],"logLevels":["DEBUG","INFO"],"vendor":{"preserve":true}})";

    ctx->setAppInstanceId(inst);
    ctx->setApplicationLaunchParams(appId,
                                    launchIntent,
                                    launchArgs,
                                    WPEFramework::Exchange::ILifecycleManager::LifecycleState::ACTIVE,
                                    runtimeConfigPayload);
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx);

    WPEFramework::Core::hresult result = impl.CloseApp(
        appId,
        WPEFramework::Exchange::ILifecycleManagerState::AppCloseReason::KILL_AND_RUN);

    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "CloseApp returns ERROR_NONE for KILL_AND_RUN");
    L0Test::ExpectEqU32(tr, static_cast<uint32_t>(impl.killCallCount), 1u,
        "KillApp is called once when CloseApp is invoked");
    L0Test::ExpectTrue(tr, impl.killedAppInstanceId == inst,
        "KillApp receives the current appInstanceId");
    L0Test::ExpectEqU32(tr, static_cast<uint32_t>(impl.spawnCallCount), 0u,
        "SpawnApp is deferred until the app reaches UNLOADED");
    L0Test::ExpectEqU32(tr,
        static_cast<uint32_t>(LifecycleManagerImplementationTest::getPendingRespawnCount(impl)),
        1u,
        "pending respawn is stored after CloseApp(KILL_AND_RUN)");
    L0Test::ExpectEqU32(tr,
        static_cast<uint32_t>(LifecycleManagerImplementationTest::getPendingRespawnTargetState(impl, inst)),
        static_cast<uint32_t>(WPEFramework::Exchange::ILifecycleManager::LifecycleState::PAUSED),
        "pending respawn target state is PAUSED for KILL_AND_RUN");

    WPEFramework::Core::JSON::VariantContainer params;
    params["appId"]             = appId;
    params["appInstanceId"]     = inst;
    params["oldLifecycleState"] = static_cast<uint32_t>(
        WPEFramework::Exchange::ILifecycleManager::LifecycleState::TERMINATING);
    params["newLifecycleState"] = static_cast<uint32_t>(
        WPEFramework::Exchange::ILifecycleManager::LifecycleState::UNLOADED);
    params["navigationIntent"]  = std::string("");
    params["errorReason"]       = std::string("");

    LifecycleManagerImplementationTest::callDispatch(
        impl,
        LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_APPSTATECHANGED,
        params);

    L0Test::ExpectTrue(tr,
        LifecycleManagerImplementationTest::getLoadedApps(impl).empty(),
        "old app context is removed after the UNLOADED event");
    L0Test::ExpectEqU32(tr, static_cast<uint32_t>(impl.spawnCallCount), 1u,
        "SpawnApp is triggered after the UNLOADED event");
    L0Test::ExpectTrue(tr, impl.spawnedAppId == appId,
        "respawn uses the original appId");
    L0Test::ExpectEqStr(tr, impl.spawnedRuntimeConfigPayload, runtimeConfigPayload,
        "respawn preserves the opaque runtime config payload");
    L0Test::ExpectEqU32(tr,
        static_cast<uint32_t>(impl.spawnedTargetState),
        static_cast<uint32_t>(WPEFramework::Exchange::ILifecycleManager::LifecycleState::PAUSED),
        "respawn starts in PAUSED state for KILL_AND_RUN");
    L0Test::ExpectEqU32(tr,
        static_cast<uint32_t>(LifecycleManagerImplementationTest::getPendingRespawnCount(impl)),
        0u,
        "pending respawn is cleared after unload confirmation");

    return tr.failures;
}

uint32_t Test_Impl_CloseAppSuspendModeRequestsPausedState()
{
    L0Test::TestResult tr;

    RespawnTrackingLifecycleManagerImpl impl;

    auto ctx = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.suspend-mode");
    std::string inst = "inst-suspend-mode-001";
    const std::string appId = "com.test.suspend-mode";
    const std::string launchIntent = "intent://suspend-mode";
    ctx->setAppInstanceId(inst);
    ctx->setMostRecentIntent(launchIntent);
    ctx->setApplicationLaunchParams(
        appId,
        launchIntent,
        "",
        WPEFramework::Exchange::ILifecycleManager::LifecycleState::ACTIVE,
        R"({"capabilities":"dial-app, suspend-mode"})");
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx);

    const WPEFramework::Core::hresult result = impl.CloseApp(
        appId,
        WPEFramework::Exchange::ILifecycleManagerState::AppCloseReason::USER_EXIT);

    L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
        "CloseApp succeeds for suspend-mode apps");
    L0Test::ExpectEqU32(tr, static_cast<uint32_t>(impl.setTargetStateCallCount), 1u,
        "CloseApp requests a lifecycle state transition for suspend-mode apps");
    L0Test::ExpectTrue(tr, impl.pausedAppInstanceId == inst,
        "PAUSED state is requested for the current app instance");
    L0Test::ExpectEqU32(tr,
        static_cast<uint32_t>(impl.requestedTargetState),
        static_cast<uint32_t>(WPEFramework::Exchange::ILifecycleManager::LifecycleState::PAUSED),
        "suspend-mode apps follow the same PAUSED close path");
    L0Test::ExpectTrue(tr, impl.pausedLaunchIntent == launchIntent,
        "PAUSED transition preserves the app intent");
    L0Test::ExpectEqU32(tr, static_cast<uint32_t>(impl.killCallCount), 0u,
        "suspend-mode apps are not killed");
    L0Test::ExpectEqU32(tr,
        static_cast<uint32_t>(LifecycleManagerImplementationTest::getPendingRespawnCount(impl)),
        0u,
        "suspend-mode apps do not queue a respawn");

    return tr.failures;
}

namespace {
// Adds a loaded ACTIVE app with the given runtime capabilities to the implementation.
void AddLoadedAppWithCapabilities(RespawnTrackingLifecycleManagerImpl& impl,
                                  const std::string& appId,
                                  const std::string& appInstanceId,
                                  const std::string& capabilities)
{
    auto ctx = std::make_shared<WPEFramework::Plugin::ApplicationContext>(appId);
    std::string instanceId = appInstanceId; // setAppInstanceId needs a non-const string
    ctx->setAppInstanceId(instanceId);
    ctx->setMostRecentIntent("intent://" + appId);
    // JSON-encode the capability string so backslashes in escaped-comma cases survive parsing.
    std::string capabilitiesJson = "\"";
    for (const char ch : capabilities) {
        if (('\\' == ch) || ('"' == ch)) {
            capabilitiesJson.push_back('\\');
        }
        capabilitiesJson.push_back(ch);
    }
    capabilitiesJson.push_back('"');
    ctx->setApplicationLaunchParams(
        appId,
        "intent://" + appId,
        "",
        WPEFramework::Exchange::ILifecycleManager::LifecycleState::ACTIVE,
        "{\"capabilities\":" + capabilitiesJson + "}");
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx);
}
} // namespace

uint32_t Test_Impl_CloseAppSuspendModePauseFailureFallsBackToKill()
{
    L0Test::TestResult tr;
    using Reason = WPEFramework::Exchange::ILifecycleManagerState::AppCloseReason;

    // USER_EXIT: pause fails, app is killed and not respawned (same as develop).
    {
        RespawnTrackingLifecycleManagerImpl impl;
        impl.setTargetStateResult = WPEFramework::Core::ERROR_GENERAL;
        AddLoadedAppWithCapabilities(impl, "com.test.pause-fails", "inst-pause-fails", "suspend-mode");

        const WPEFramework::Core::hresult result = impl.CloseApp("com.test.pause-fails", Reason::USER_EXIT);

        L0Test::ExpectEqU32(tr, result, WPEFramework::Core::ERROR_NONE,
            "CloseApp succeeds by killing when pausing a suspend-mode app fails");
        L0Test::ExpectEqU32(tr, static_cast<uint32_t>(impl.setTargetStateCallCount), 1u,
            "PAUSED is attempted first");
        L0Test::ExpectEqU32(tr, static_cast<uint32_t>(impl.killCallCount), 1u,
            "A failed pause falls back to KillApp");
        L0Test::ExpectTrue(tr, impl.killedAppInstanceId == "inst-pause-fails",
            "The fallback kills the current app instance");
        L0Test::ExpectEqU32(tr,
            static_cast<uint32_t>(LifecycleManagerImplementationTest::getPendingRespawnCount(impl)), 0u,
            "USER_EXIT fallback does not queue a respawn");
    }

    // ERROR: pause fails, app is killed and not respawned (same as develop).
    {
        RespawnTrackingLifecycleManagerImpl impl;
        impl.setTargetStateResult = WPEFramework::Core::ERROR_GENERAL;
        AddLoadedAppWithCapabilities(impl, "com.test.pause-fails-error", "inst-pause-fails-error", "suspend-mode");

        L0Test::ExpectEqU32(tr, impl.CloseApp("com.test.pause-fails-error", Reason::ERROR),
            WPEFramework::Core::ERROR_NONE, "ERROR fallback succeeds");
        L0Test::ExpectEqU32(tr, static_cast<uint32_t>(impl.setTargetStateCallCount), 1u,
            "ERROR close attempts PAUSED first");
        L0Test::ExpectEqU32(tr, static_cast<uint32_t>(impl.killCallCount), 1u,
            "ERROR fallback kills the app");
        L0Test::ExpectEqU32(tr,
            static_cast<uint32_t>(LifecycleManagerImplementationTest::getPendingRespawnCount(impl)), 0u,
            "ERROR fallback does not queue a respawn");
    }

    return tr.failures;
}

uint32_t Test_Impl_CloseAppSuspendModeRestartReasonsKeepKillAndRespawn()
{
    L0Test::TestResult tr;
    using Reason = WPEFramework::Exchange::ILifecycleManagerState::AppCloseReason;
    using State = WPEFramework::Exchange::ILifecycleManager::LifecycleState;

    struct Case {
        Reason reason;
        State respawnState;
        const char* name;
    };
    const Case cases[] = {
        { Reason::KILL_AND_RUN,      State::PAUSED, "KILL_AND_RUN" },
        { Reason::KILL_AND_ACTIVATE, State::ACTIVE, "KILL_AND_ACTIVATE" },
    };

    for (const auto& testCase : cases) {
        RespawnTrackingLifecycleManagerImpl impl;
        const std::string inst = "inst-suspend-restart";
        AddLoadedAppWithCapabilities(impl, "com.test.suspend-restart", inst, "dial-app,suspend-mode");

        L0Test::ExpectEqU32(tr, impl.CloseApp("com.test.suspend-restart", testCase.reason),
            WPEFramework::Core::ERROR_NONE, testCase.name);
        L0Test::ExpectEqU32(tr, static_cast<uint32_t>(impl.setTargetStateCallCount), 0u,
            "Restart reasons do not pause suspend-mode apps");
        L0Test::ExpectEqU32(tr, static_cast<uint32_t>(impl.killCallCount), 1u,
            "Restart reasons kill suspend-mode apps, as on develop");
        L0Test::ExpectEqU32(tr,
            static_cast<uint32_t>(LifecycleManagerImplementationTest::getPendingRespawnCount(impl)), 1u,
            "Restart reasons queue a respawn, as on develop");
        L0Test::ExpectEqU32(tr,
            static_cast<uint32_t>(LifecycleManagerImplementationTest::getPendingRespawnTargetState(impl, inst)),
            static_cast<uint32_t>(testCase.respawnState),
            "Respawn target state matches develop");
    }
    return tr.failures;
}

uint32_t Test_Impl_CloseAppWithoutSuspendModeKillsApp()
{
    L0Test::TestResult tr;
    using Reason = WPEFramework::Exchange::ILifecycleManagerState::AppCloseReason;

    // Each entry: capabilities string that must NOT be treated as suspend-mode.
    const char* const capabilityLists[] = {
        "",
        "dial-app,wan-lan",
        "suspend-mode-extra",
        "not-suspend-mode",
        "dial-app\\,suspend-mode",   // escaped comma: one token "dial-app,suspend-mode"
    };

    for (const char* capabilities : capabilityLists) {
        RespawnTrackingLifecycleManagerImpl impl;
        AddLoadedAppWithCapabilities(impl, "com.test.no-suspend", "inst-no-suspend", capabilities);

        L0Test::ExpectEqU32(tr, impl.CloseApp("com.test.no-suspend", Reason::USER_EXIT),
            WPEFramework::Core::ERROR_NONE, "CloseApp succeeds for apps without suspend-mode");
        L0Test::ExpectEqU32(tr, static_cast<uint32_t>(impl.setTargetStateCallCount), 0u,
            "Apps without suspend-mode are not paused");
        L0Test::ExpectEqU32(tr, static_cast<uint32_t>(impl.killCallCount), 1u,
            "Apps without suspend-mode are killed");
    }
    return tr.failures;
}

uint32_t Test_Impl_CloseAppSuspendModeCapabilityParsing()
{
    L0Test::TestResult tr;
    using Reason = WPEFramework::Exchange::ILifecycleManagerState::AppCloseReason;

    // Each entry: capabilities string that MUST be treated as suspend-mode.
    const char* const capabilityLists[] = {
        "suspend-mode",
        " Suspend-Mode ",
        "suspend-mode=1",
        "dial-app,suspend-mode",
        "storage=a\\,b,suspend-mode",   // escaped comma inside an earlier value
    };

    for (const char* capabilities : capabilityLists) {
        RespawnTrackingLifecycleManagerImpl impl;
        AddLoadedAppWithCapabilities(impl, "com.test.suspend", "inst-suspend", capabilities);

        L0Test::ExpectEqU32(tr, impl.CloseApp("com.test.suspend", Reason::USER_EXIT),
            WPEFramework::Core::ERROR_NONE, "CloseApp succeeds for suspend-mode apps");
        L0Test::ExpectEqU32(tr, static_cast<uint32_t>(impl.setTargetStateCallCount), 1u,
            "suspend-mode is recognised and PAUSED is requested");
        L0Test::ExpectEqU32(tr, static_cast<uint32_t>(impl.killCallCount), 0u,
            "Recognised suspend-mode apps are not killed");
    }
    return tr.failures;
}
// ─────────────────────────────────────────────────────────────────────────────
// handleRuntimeManagerEvent "onTerminated" — unknown appInstanceId
// callDispatch(RUNTIME) reaches handleRuntimeManagerEvent synchronously.
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_RuntimeEventOnTerminatedUnknownApp()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    WPEFramework::Core::JSON::VariantContainer params;
    params["name"]             = std::string("onTerminated");
    params["appInstanceId"]    = std::string("inst-no-such");
    params["appId"]            = std::string("");
    params["state"]            = static_cast<uint32_t>(0);
    params["errorCode"]        = std::string("");
    params["oldLifecycleState"]= static_cast<uint32_t>(0);
    params["newLifecycleState"]= static_cast<uint32_t>(0);
    params["errorReason"]      = std::string("");
    params["navigationIntent"] = std::string("");

    bool noThrow = true;
    try {
        LifecycleManagerImplementationTest::callDispatch(
            impl,
            LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_RUNTIME,
            params);
    } catch (...) {
        noThrow = false;
    }
    L0Test::ExpectTrue(tr, noThrow,
        "onTerminated with unknown appInstanceId does not throw");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// handleRuntimeManagerEvent "onTerminated" — app in TERMINATING state
// Context is in TERMINATING state, so the unexpected-termination branch is skipped
// and addStateTransitionRequest("onAppTerminating") is called directly.
// mPendingStateTransition=false → falls into the "wrong state transition" else branch.
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_RuntimeEventOnTerminatedAppInTerminatingState()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    auto ctx = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.terminating");
    std::string inst = "inst-terminating-001";
    ctx->setAppInstanceId(inst);
    // Put context into TERMINATING state via TerminatingState
    delete static_cast<WPEFramework::Plugin::State*>(ctx->getState());
    ctx->setState(
        new WPEFramework::Plugin::TerminatingState(ctx.get()));
    ctx->mPendingStateTransition = false;
    ctx->mPendingEventName       = "";
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx);

    WPEFramework::Core::JSON::VariantContainer params;
    params["name"]             = std::string("onTerminated");
    params["appInstanceId"]    = inst;
    params["appId"]            = std::string("");
    params["state"]            = static_cast<uint32_t>(0);
    params["errorCode"]        = std::string("");
    params["oldLifecycleState"]= static_cast<uint32_t>(0);
    params["newLifecycleState"]= static_cast<uint32_t>(0);
    params["errorReason"]      = std::string("");
    params["navigationIntent"] = std::string("");

    bool noThrow = true;
    try {
        LifecycleManagerImplementationTest::callDispatch(
            impl,
            LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_RUNTIME,
            params);
    } catch (...) {
        noThrow = false;
    }
    L0Test::ExpectTrue(tr, noThrow,
        "onTerminated for TERMINATING app calls addStateTransitionRequest without crash");

    // StateTransitionHandler background thread uses ctx; wait for it to finish.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    LifecycleManagerImplementationTest::getLoadedApps(impl).clear();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// handleRuntimeManagerEvent "onTerminated" — unexpected termination path
// Context is NOT in TERMINATING state (ACTIVE) → unexpected termination path fires.
// RequestHandler::terminate / updateState both return false because no real handler
// is configured → LOGERR branch at line 635 is hit.
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_RuntimeEventOnTerminatedUnexpected()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    auto ctx = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.unexpected");
    std::string inst = "inst-unexpected-001";
    ctx->setAppInstanceId(inst);
    // ACTIVE state → not TERMINATING → triggers unexpected-termination branch
    delete static_cast<WPEFramework::Plugin::State*>(ctx->getState());
    ctx->setState(
        new WPEFramework::Plugin::ActiveState(ctx.get()));
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx);

    WPEFramework::Core::JSON::VariantContainer params;
    params["name"]             = std::string("onTerminated");
    params["appInstanceId"]    = inst;
    params["appId"]            = std::string("");
    params["state"]            = static_cast<uint32_t>(0);
    params["errorCode"]        = std::string("");
    params["oldLifecycleState"]= static_cast<uint32_t>(0);
    params["newLifecycleState"]= static_cast<uint32_t>(0);
    params["errorReason"]      = std::string("");
    params["navigationIntent"] = std::string("");

    bool noThrow = true;
    try {
        LifecycleManagerImplementationTest::callDispatch(
            impl,
            LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_RUNTIME,
            params);
    } catch (...) {
        noThrow = false;
    }
    L0Test::ExpectTrue(tr, noThrow,
        "unexpected onTerminated branch does not throw");

    // StateTransitionHandler background thread uses ctx; wait for it to finish.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    LifecycleManagerImplementationTest::getLoadedApps(impl).clear();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// handleRuntimeManagerEvent "onStateChanged" RUNNING — unknown app
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_RuntimeEventOnStateChangedRunningUnknownApp()
{
    L0Test::TestResult tr;

    using RuntimeState = WPEFramework::Exchange::IRuntimeManager::RuntimeState;

    ConcreteLifecycleManagerImpl impl;

    WPEFramework::Core::JSON::VariantContainer params;
    params["name"]             = std::string("onStateChanged");
    params["appInstanceId"]    = std::string("inst-no-such");
    params["appId"]            = std::string("");
    params["state"]            = static_cast<uint32_t>(RuntimeState::RUNTIME_STATE_RUNNING);
    params["errorCode"]        = std::string("");
    params["oldLifecycleState"]= static_cast<uint32_t>(0);
    params["newLifecycleState"]= static_cast<uint32_t>(0);
    params["errorReason"]      = std::string("");
    params["navigationIntent"] = std::string("");

    bool noThrow = true;
    try {
        LifecycleManagerImplementationTest::callDispatch(
            impl,
            LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_RUNTIME,
            params);
    } catch (...) {
        noThrow = false;
    }
    L0Test::ExpectTrue(tr, noThrow,
        "onStateChanged RUNNING unknown app does not throw");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// handleRuntimeManagerEvent "onStateChanged" RUNNING — known app
// mPendingStateTransition=false → takes the "wrong state transition" else path.
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_RuntimeEventOnStateChangedRunningKnownApp()
{
    L0Test::TestResult tr;

    using RuntimeState = WPEFramework::Exchange::IRuntimeManager::RuntimeState;

    ConcreteLifecycleManagerImpl impl;

    auto ctx = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.running");
    std::string inst = "inst-running-001";
    ctx->setAppInstanceId(inst);
    ctx->mPendingStateTransition = false;
    ctx->mPendingEventName       = "";
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx);

    WPEFramework::Core::JSON::VariantContainer params;
    params["name"]             = std::string("onStateChanged");
    params["appInstanceId"]    = inst;
    params["appId"]            = std::string("");
    params["state"]            = static_cast<uint32_t>(RuntimeState::RUNTIME_STATE_RUNNING);
    params["errorCode"]        = std::string("");
    params["oldLifecycleState"]= static_cast<uint32_t>(0);
    params["newLifecycleState"]= static_cast<uint32_t>(0);
    params["errorReason"]      = std::string("");
    params["navigationIntent"] = std::string("");

    bool noThrow = true;
    try {
        LifecycleManagerImplementationTest::callDispatch(
            impl,
            LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_RUNTIME,
            params);
    } catch (...) {
        noThrow = false;
    }
    L0Test::ExpectTrue(tr, noThrow,
        "onStateChanged RUNNING known app calls addStateTransitionRequest without crash");

    // StateTransitionHandler background thread uses ctx; wait for it to finish.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    LifecycleManagerImplementationTest::getLoadedApps(impl).clear();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// handleRuntimeManagerEvent "onFailure"
//         lines 677-692 (notifyOnFailure body — unknown appInstanceId path).
// notifyOnFailure calls dispatchEvent; to avoid the dangling-pointer crash we
// keep impl alive with a 200 ms sleep.
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_RuntimeEventOnFailure()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    // Register a notification observer so the ONFAILURE dispatch actually iterates.
    L0Test::FakeLcmNotification* notif = new L0Test::FakeLcmNotification();
    impl.Register(
        static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(notif));

    WPEFramework::Core::JSON::VariantContainer params;
    params["name"]             = std::string("onFailure");
    params["appInstanceId"]    = std::string("inst-fail-001");
    params["appId"]            = std::string("");
    params["state"]            = static_cast<uint32_t>(0);
    params["errorCode"]        = std::string("container_error");
    params["oldLifecycleState"]= static_cast<uint32_t>(0);
    params["newLifecycleState"]= static_cast<uint32_t>(0);
    params["errorReason"]      = std::string("");
    params["navigationIntent"] = std::string("");

    bool noThrow = true;
    try {
        LifecycleManagerImplementationTest::callDispatch(
            impl,
            LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_RUNTIME,
            params);
    } catch (...) {
        noThrow = false;
    }
    L0Test::ExpectTrue(tr, noThrow,
        "onFailure dispatch does not throw");

    L0Test::ExpectTrue(tr, impl.WaitForPendingJobs(),
        "onFailure job completes before fixture teardown");

    impl.Unregister(
        static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(notif));
    notif->Release();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// notifyOnFailure — known appInstanceId path
// Called indirectly via Dispatch(RUNTIME, onFailure) with a loaded context.
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_NotifyOnFailureKnownApp()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    auto ctx = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.failapp");
    std::string inst = "inst-failapp-001";
    ctx->setAppInstanceId(inst);
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx);

    L0Test::FakeLcmNotification* notif = new L0Test::FakeLcmNotification();
    impl.Register(
        static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(notif));

    WPEFramework::Core::JSON::VariantContainer params;
    params["name"]             = std::string("onFailure");
    params["appInstanceId"]    = inst;
    params["appId"]            = std::string("");
    params["state"]            = static_cast<uint32_t>(0);
    params["errorCode"]        = std::string("oom_killed");
    params["oldLifecycleState"]= static_cast<uint32_t>(0);
    params["newLifecycleState"]= static_cast<uint32_t>(0);
    params["errorReason"]      = std::string("");
    params["navigationIntent"] = std::string("");

    bool noThrow = true;
    try {
        LifecycleManagerImplementationTest::callDispatch(
            impl,
            LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_RUNTIME,
            params);
    } catch (...) {
        noThrow = false;
    }
    L0Test::ExpectTrue(tr, noThrow,
        "notifyOnFailure with known app does not throw");

    L0Test::ExpectTrue(tr, impl.WaitForPendingJobs(),
        "known-app onFailure job completes before fixture teardown");

    impl.Unregister(
        static_cast<WPEFramework::Exchange::ILifecycleManager::INotification*>(notif));
    notif->Release();

    // ctx memory is managed by shared_ptr; clean up the list
    LifecycleManagerImplementationTest::getLoadedApps(impl).clear();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// handleRuntimeManagerEvent "onStarted"
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_RuntimeEventOnStarted()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    WPEFramework::Core::JSON::VariantContainer params;
    params["name"]             = std::string("onStarted");
    params["appInstanceId"]    = std::string("inst-started-001");
    params["appId"]            = std::string("");
    params["state"]            = static_cast<uint32_t>(0);
    params["errorCode"]        = std::string("");
    params["oldLifecycleState"]= static_cast<uint32_t>(0);
    params["newLifecycleState"]= static_cast<uint32_t>(0);
    params["errorReason"]      = std::string("");
    params["navigationIntent"] = std::string("");

    bool noThrow = true;
    try {
        LifecycleManagerImplementationTest::callDispatch(
            impl,
            LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_RUNTIME,
            params);
    } catch (...) {
        noThrow = false;
    }
    L0Test::ExpectTrue(tr, noThrow,
        "onStarted runtime event does not throw");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// handleWindowManagerEvent "onUserInactivity"
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_WindowEventOnUserInactivity()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    WPEFramework::Core::JSON::VariantContainer params;
    params["name"]             = std::string("onUserInactivity");
    params["appInstanceId"]    = std::string("");
    params["appId"]            = std::string("");
    params["oldLifecycleState"]= static_cast<uint32_t>(0);
    params["newLifecycleState"]= static_cast<uint32_t>(0);
    params["errorReason"]      = std::string("");
    params["navigationIntent"] = std::string("");

    bool noThrow = true;
    try {
        LifecycleManagerImplementationTest::callDispatch(
            impl,
            LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_WINDOW,
            params);
    } catch (...) {
        noThrow = false;
    }
    L0Test::ExpectTrue(tr, noThrow,
        "onUserInactivity window event does not throw");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// handleWindowManagerEvent "onDisconnect"
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_WindowEventOnDisconnect()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    WPEFramework::Core::JSON::VariantContainer params;
    params["name"]             = std::string("onDisconnect");
    params["appInstanceId"]    = std::string("");
    params["appId"]            = std::string("");
    params["oldLifecycleState"]= static_cast<uint32_t>(0);
    params["newLifecycleState"]= static_cast<uint32_t>(0);
    params["errorReason"]      = std::string("");
    params["navigationIntent"] = std::string("");

    bool noThrow = true;
    try {
        LifecycleManagerImplementationTest::callDispatch(
            impl,
            LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_WINDOW,
            params);
    } catch (...) {
        noThrow = false;
    }
    L0Test::ExpectTrue(tr, noThrow,
        "onDisconnect window event does not throw");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// handleWindowManagerEvent "onReady" — unknown appInstanceId
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_WindowEventOnReadyUnknownApp()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    WPEFramework::Core::JSON::VariantContainer params;
    params["name"]             = std::string("onReady");
    params["appInstanceId"]    = std::string("inst-no-such");
    params["appId"]            = std::string("");
    params["oldLifecycleState"]= static_cast<uint32_t>(0);
    params["newLifecycleState"]= static_cast<uint32_t>(0);
    params["errorReason"]      = std::string("");
    params["navigationIntent"] = std::string("");

    bool noThrow = true;
    try {
        LifecycleManagerImplementationTest::callDispatch(
            impl,
            LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_WINDOW,
            params);
    } catch (...) {
        noThrow = false;
    }
    L0Test::ExpectTrue(tr, noThrow,
        "onReady window event with unknown app does not throw");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// handleWindowManagerEvent "onReady" — known app, wrong transition
// mPendingStateTransition=false triggers the else path in addStateTransitionRequest.
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_WindowEventOnReadyKnownAppWrongTransition()
{
    L0Test::TestResult tr;

    ConcreteLifecycleManagerImpl impl;

    auto ctx = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.onready");
    std::string inst = "inst-onready-001";
    ctx->setAppInstanceId(inst);
    ctx->mPendingStateTransition = false;  // triggers else path in addStateTransitionRequest
    ctx->mPendingEventName       = "";
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx);

    WPEFramework::Core::JSON::VariantContainer params;
    params["name"]             = std::string("onReady");
    params["appInstanceId"]    = inst;
    params["appId"]            = std::string("");
    params["oldLifecycleState"]= static_cast<uint32_t>(0);
    params["newLifecycleState"]= static_cast<uint32_t>(0);
    params["errorReason"]      = std::string("");
    params["navigationIntent"] = std::string("");

    bool noThrow = true;
    try {
        LifecycleManagerImplementationTest::callDispatch(
            impl,
            LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_WINDOW,
            params);
    } catch (...) {
        noThrow = false;
    }
    L0Test::ExpectTrue(tr, noThrow,
        "onReady known app (wrong transition) does not throw");

    LifecycleManagerImplementationTest::getLoadedApps(impl).clear();

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// addStateTransitionRequest — matching pending transition (true branch)
// mPendingStateTransition=true AND mPendingEventName == "onAppRunning"
// RequestHandler not configured → updateState returns false, but the printf/fflush
// lines are still covered.
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_Impl_RuntimeEventOnStateChangedMatchingPendingTransition()
{
    L0Test::TestResult tr;

    using RuntimeState = WPEFramework::Exchange::IRuntimeManager::RuntimeState;

    ConcreteLifecycleManagerImpl impl;

    auto ctx = std::make_shared<WPEFramework::Plugin::ApplicationContext>("com.test.pending");
    std::string inst = "inst-pending-001";
    ctx->setAppInstanceId(inst);
    ctx->mPendingStateTransition = true;
    ctx->mPendingEventName       = "onAppRunning";  // matches the event passed
    LifecycleManagerImplementationTest::getLoadedApps(impl).push_back(ctx);

    WPEFramework::Core::JSON::VariantContainer params;
    params["name"]             = std::string("onStateChanged");
    params["appInstanceId"]    = inst;
    params["appId"]            = std::string("");
    params["state"]            = static_cast<uint32_t>(RuntimeState::RUNTIME_STATE_RUNNING);
    params["errorCode"]        = std::string("");
    params["oldLifecycleState"]= static_cast<uint32_t>(0);
    params["newLifecycleState"]= static_cast<uint32_t>(0);
    params["errorReason"]      = std::string("");
    params["navigationIntent"] = std::string("");

    bool noThrow = true;
    try {
        LifecycleManagerImplementationTest::callDispatch(
            impl,
            LifecycleManagerImplementationTest::EventNames::LIFECYCLE_MANAGER_EVENT_RUNTIME,
            params);
    } catch (...) {
        noThrow = false;
    }
    L0Test::ExpectTrue(tr, noThrow,
        "addStateTransitionRequest matching pending event does not throw");

    // StateTransitionHandler background thread uses ctx; wait for it to finish.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    LifecycleManagerImplementationTest::getLoadedApps(impl).clear();

    return tr.failures;
}
