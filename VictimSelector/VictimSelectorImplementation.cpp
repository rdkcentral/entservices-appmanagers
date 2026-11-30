/*
 * If not stated otherwise in this file or this component's LICENSE file the
 * following copyright and licenses apply:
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
 */

#include "VictimSelectorImplementation.h"
#include "Telemetry/TelemetryMarkers.h"
#include "Telemetry/UtilsTelemetryMetrics.h"
#include <interfaces/ITelemetryMetrics.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>
#include <utility>
#include <vector>

namespace WPEFramework {
namespace Plugin {

namespace {
constexpr const char* APP_PRIORITY_PROPERTY = "priority";
/* Apps without a stored priority are treated as ordinary eviction candidates. */
constexpr uint32_t DEFAULT_APP_PRIORITY = 2;
}

SERVICE_REGISTRATION(VictimSelectorImplementation, 1, 0);

void VictimSelectorImplementation::AppManagerNotification::OnAppLifecycleStateChanged(
    const string& appId, const string& appInstanceId,
    const Exchange::IAppManager::AppLifecycleState newState,
    const Exchange::IAppManager::AppLifecycleState oldState,
    const Exchange::IAppManager::AppErrorReason errorReason) {
    mParent.onAppLifecycleStateChanged(appId, appInstanceId, newState, oldState, errorReason);
}

VictimSelectorImplementation::VictimSelectorImplementation()
    : mService(nullptr)
    , mAppManager(nullptr)
    , mRuntimeManager(nullptr)
    , mAppManagerNotification(*this)
    , mAppManagerRegistered(false)
    , mNotification(nullptr)
    , mPendingEvictionType(EVICTION_TYPE_SOFT)
    , mEvictionInProgress(false) {
}

VictimSelectorImplementation::~VictimSelectorImplementation() {
    releaseAppManager();
    std::lock_guard<std::mutex> guard(mLock);
    if (nullptr != mNotification) {
        mNotification->Release();
        mNotification = nullptr;
    }
}

Core::hresult VictimSelectorImplementation::Register(Exchange::IVictimSelector::INotification* notification) {
    if (nullptr == notification) {
        return Core::ERROR_BAD_REQUEST;
    }

    std::lock_guard<std::mutex> guard(mLock);
    if (nullptr != mNotification) {
        mNotification->Release();
    }
    mNotification = notification;
    mNotification->AddRef();
    return Core::ERROR_NONE;
}

Core::hresult VictimSelectorImplementation::Unregister(Exchange::IVictimSelector::INotification* notification) {
    ASSERT(nullptr != notification);

    std::lock_guard<std::mutex> guard(mLock);
    if ((nullptr == mNotification) || (mNotification != notification)) {
        return Core::ERROR_GENERAL;
    }

    mNotification->Release();
    mNotification = nullptr;
    return Core::ERROR_NONE;
}

Core::hresult VictimSelectorImplementation::Configure(PluginHost::IShell* service) {
    SYSLOG(Logging::Startup, (_T("VictimSelectorImplementation::Configure entry")));

    Core::hresult result = Core::ERROR_BAD_REQUEST;
    if (nullptr == service) {
        SYSLOG(Logging::Startup, (_T("VictimSelectorImplementation::Configure: service is not valid")));
        LOGERR("VictimSelector configuration failed: service is null");
    } else {
        mService = service;
        mService->AddRef();
        mAppManager = mService->QueryInterfaceByCallsign<Exchange::IAppManager>("org.rdk.AppManager");
        mRuntimeManager = mService->QueryInterfaceByCallsign<Exchange::IRuntimeManager>("org.rdk.RuntimeManager");
        if ((nullptr == mAppManager) || (nullptr == mRuntimeManager)) {
            if (nullptr == mAppManager) {
                LOGERR("VictimSelector configuration failed: AppManager is unavailable");
            }
            if (nullptr == mRuntimeManager) {
                LOGERR("VictimSelector configuration failed: RuntimeManager is unavailable");
            }
            result = Core::ERROR_UNAVAILABLE;
        } else {
            result = mAppManager->Register(&mAppManagerNotification);
            mAppManagerRegistered = (Core::ERROR_NONE == result);
            if (Core::ERROR_NONE != result) {
                LOGERR("VictimSelector configuration failed: unable to register AppManager notification (status=%d)", result);
            }
        }

        if (Core::ERROR_NONE != result) {
            releaseAppManager();
        }
    }

    SYSLOG(Logging::Startup, (_T("VictimSelectorImplementation::Configure exit: result=%d"), result));
    return result;
}

void VictimSelectorImplementation::releaseAppManager() {
    std::lock_guard<std::mutex> evictGuard(mEvictLock);
    PluginHost::IShell* service = nullptr;
    {
        std::lock_guard<std::mutex> guard(mLock);
        mPendingAppId.clear();
        mPendingTelemetry.clear();
        mPendingEvictionType = EVICTION_TYPE_SOFT;
        mEvictionInProgress = false;
        service = mService;
        mService = nullptr;
    }
    if (nullptr != mAppManager) {
        if (mAppManagerRegistered) {
            mAppManager->Unregister(&mAppManagerNotification);
            mAppManagerRegistered = false;
        }
        mAppManager->Release();
        mAppManager = nullptr;
    }
    if (nullptr != mRuntimeManager) {
        mRuntimeManager->Release();
        mRuntimeManager = nullptr;
    }
    if (nullptr != service) {
        service->Release();
    }
}

/* Priority is owned by the platform integration, which stores it per app via
 * IAppManager::SetAppProperty("priority", "<0|1|2>"). 0 means never evict. */
uint32_t VictimSelectorImplementation::getAppPriority(const std::string& appId) const {
    if (nullptr == mAppManager) {
        return DEFAULT_APP_PRIORITY;
    }

    std::string value;
    if ((Core::ERROR_NONE != mAppManager->GetAppProperty(appId, APP_PRIORITY_PROPERTY, value)) || value.empty()) {
        return DEFAULT_APP_PRIORITY;
    }

    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(value.c_str(), &end, 10);
    if ((value.c_str() == end) || ('\0' != *end) || (std::numeric_limits<uint32_t>::max() < parsed)) {
        return DEFAULT_APP_PRIORITY;
    }
    return static_cast<uint32_t>(parsed);
}

bool VictimSelectorImplementation::readSystemRamUsage(std::istream& memInfo, uint64_t& usage) {
    uint64_t total = 0;
    uint64_t available = 0;
    bool hasTotal = false;
    bool hasAvailable = false;
    std::string line;
    while (std::getline(memInfo, line)) {
        std::istringstream entry(line);
        std::string key;
        entry >> key;
        if (("MemTotal:" != key) && ("MemAvailable:" != key)) {
            continue;
        }
        uint64_t value = 0;
        std::string unit;
        entry >> std::ws;
        if ('-' == entry.peek()) {
            return false;
        }
        if (!(entry >> value >> unit) || ("kB" != unit)) {
            return false;
        }
        if ("MemTotal:" == key) {
            total = value;
            hasTotal = true;
        } else {
            available = value;
            hasAvailable = true;
        }
    }
    if (memInfo.bad() || !hasTotal || !hasAvailable || (0 == total) ||
        (available > total) || ((total - available) > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) / 1024)) {
        return false;
    }
    usage = (total - available) * 1024;
    return true;
}

bool VictimSelectorImplementation::buildVictimSelectionTelemetry(const std::string& appId,
    const std::string& runtimeInfo, uint32_t runningAppsCount, uint32_t suspendedAppsCount,
    std::istream& memInfo, std::string& payload) {
    payload.clear();
    uint64_t systemRamUsage = 0;
    JsonObject stats;
    if (!readSystemRamUsage(memInfo, systemRamUsage) || !stats.FromString(runtimeInfo) ||
        !stats.HasLabel("gpu") || (JsonValue::type::OBJECT != stats["gpu"].Content())) {
        return false;
    }
    const JsonObject gpu = stats["gpu"].Object();
    if (!gpu.HasLabel("memory") || (JsonValue::type::OBJECT != gpu["memory"].Content())) {
        return false;
    }
    const JsonObject memory = gpu["memory"].Object();
    if (!memory.HasLabel("usage") || (JsonValue::type::NUMBER != memory["usage"].Content())) {
        return false;
    }
    const std::string encodedUsage = memory["usage"].Value();
    char* end = nullptr;
    errno = 0;
    const long long gpuMemoryUsage = std::strtoll(encodedUsage.c_str(), &end, 10);
    if ((ERANGE == errno) || (encodedUsage.c_str() == end) || ('\0' != *end) || (0 > gpuMemoryUsage)) {
        return false;
    }
    JsonObject telemetry;
    telemetry["appId"] = appId;
    telemetry["reclaimReason"] = "RAM";
    telemetry["systemRamUsage"] = static_cast<int64_t>(systemRamUsage);
    telemetry["gpuMemoryUsage"] = static_cast<int64_t>(gpuMemoryUsage);
    telemetry["runningAppsCount"] = static_cast<int64_t>(runningAppsCount);
    telemetry["suspendedAppsCount"] = static_cast<int64_t>(suspendedAppsCount);
    if (!telemetry.ToString(payload)) {
        payload.clear();
        return false;
    }
    return true;
}

Core::hresult VictimSelectorImplementation::selectVictim(std::string& appId, bool& isHibernated,
    std::string& telemetryPayload) {
    isHibernated = false;
    telemetryPayload.clear();
    if ((nullptr == mAppManager) || (nullptr == mRuntimeManager)) {
        return Core::ERROR_UNAVAILABLE;
    }

    Exchange::IAppManager::ILoadedAppInfoIterator* apps = nullptr;
    const Core::hresult status = mAppManager->GetLoadedApps(apps);
    if (Core::ERROR_NONE != status) {
        if (nullptr != apps) {
            apps->Release();
        }
        return status;
    }
    if (nullptr == apps) {
        return Core::ERROR_GENERAL;
    }

    struct Candidate {
        Exchange::IAppManager::LoadedAppInfo app;
        uint64_t memoryUsage;
        uint32_t priority;
        uint32_t recency;
        std::string runtimeInfo;
    };
    std::vector<Candidate> paused;
    std::vector<Candidate> suspended;
    std::vector<Candidate> hibernated;
    Exchange::IAppManager::LoadedAppInfo info;
    /* GetLoadedApps returns most recently active first, so a higher position means staler. */
    uint32_t recency = 0;
    uint32_t runningAppsCount = 0;
    uint32_t suspendedAppsCount = 0;
    while (apps->Next(info)) {
        // GetLoadedApps never reports APP_STATE_RUNNING; a running app is ACTIVE or PAUSED.
        if ((Exchange::IAppManager::APP_STATE_ACTIVE == info.lifecycleState) ||
            (Exchange::IAppManager::APP_STATE_PAUSED == info.lifecycleState)) {
            ++runningAppsCount;
        } else if (Exchange::IAppManager::APP_STATE_SUSPENDED == info.lifecycleState) {
            ++suspendedAppsCount;
        }
        const uint32_t position = recency++;
        const uint32_t priority = getAppPriority(info.appId);
        if (0 == priority) {
            continue;
        }
        std::vector<Candidate>* bucket = nullptr;
        if (Exchange::IAppManager::APP_STATE_PAUSED == info.lifecycleState) {
            bucket = &paused;
        } else if (Exchange::IAppManager::APP_STATE_SUSPENDED == info.lifecycleState) {
            bucket = &suspended;
        } else if (Exchange::IAppManager::APP_STATE_HIBERNATED == info.lifecycleState) {
            bucket = &hibernated;
        }
        if (nullptr != bucket) {
            bucket->emplace_back(Candidate{std::move(info), 0, priority, position, ""});
        }
    }
    apps->Release();

    std::vector<Candidate>* candidates = nullptr;
    if (1 == paused.size()) {
        candidates = &paused;
    } else if (!suspended.empty()) {
        candidates = &suspended;
    } else if (!hibernated.empty()) {
        candidates = &hibernated;
    }

    if ((nullptr == candidates) || candidates->empty()) {
        return Core::ERROR_NONE;
    }

    for (std::vector<Candidate>::iterator it = candidates->begin(); it != candidates->end(); ++it) {
        if (Core::ERROR_NONE == mRuntimeManager->GetInfo(it->app.appInstanceId, it->runtimeInfo)) {
            JsonObject statsObject;
            if (statsObject.FromString(it->runtimeInfo) && statsObject.HasLabel("memory")) {
                const JsonObject memoryObject = statsObject["memory"].Object();
                if (memoryObject.HasLabel("user")) {
                    const JsonObject userMemoryObject = memoryObject["user"].Object();
                    if (userMemoryObject.HasLabel("usage")) {
                        it->memoryUsage = static_cast<uint64_t>(userMemoryObject["usage"].Number());
                    }
                }
            }
        } else {
            it->runtimeInfo.clear();
        }
    }

    const Candidate& victim = *std::min_element(candidates->begin(), candidates->end(),
        [](const Candidate& left, const Candidate& right) {
            if (left.priority != right.priority) {
                return left.priority > right.priority;
            }
            if (left.memoryUsage != right.memoryUsage) {
                return left.memoryUsage > right.memoryUsage;
            }
            if (left.recency != right.recency) {
                return left.recency > right.recency;
            }
            return false;
        });
    appId = victim.app.appId;
    isHibernated = (Exchange::IAppManager::APP_STATE_HIBERNATED == victim.app.lifecycleState);
    std::ifstream memInfo("/proc/meminfo");
    if (!buildVictimSelectionTelemetry(appId, victim.runtimeInfo, runningAppsCount,
        suspendedAppsCount, memInfo, telemetryPayload)) {
        LOGWARN("VictimSelection telemetry skipped: system RAM or runtime GPU usage is unavailable or invalid for appId=%s", appId.c_str());
    }
    return Core::ERROR_NONE;
}

Core::hresult VictimSelectorImplementation::Evict(const EvictionReason reason, const EvictionType type) {
    std::unique_lock<std::mutex> evictGuard(mEvictLock);

    if (EVICTION_REASON_RAM != reason) {
        return Core::ERROR_UNAVAILABLE;
    }
    if (nullptr == mAppManager) {
        return Core::ERROR_UNAVAILABLE;
    }

    std::string pendingAppId;
    {
        std::lock_guard<std::mutex> guard(mLock);
        if (mEvictionInProgress) {
            if ((EVICTION_TYPE_HARD == type) &&
                (EVICTION_TYPE_SOFT == mPendingEvictionType) &&
                !mPendingAppId.empty()) {
                pendingAppId = mPendingAppId;
                mPendingEvictionType = EVICTION_TYPE_HARD;
            } else {
                return Core::ERROR_ILLEGAL_STATE;
            }
        } else {
            mEvictionInProgress = true;
            mPendingEvictionType = type;
        }
    }

    if (!pendingAppId.empty()) {
        const Core::hresult escalationStatus = mAppManager->KillApp(pendingAppId);
        if (Core::ERROR_NONE != escalationStatus) {
            std::lock_guard<std::mutex> guard(mLock);
            if (mEvictionInProgress &&
                (pendingAppId == mPendingAppId) &&
                (EVICTION_TYPE_HARD == mPendingEvictionType)) {
                mPendingEvictionType = EVICTION_TYPE_SOFT;
            }
        }
        return escalationStatus;
    }

    std::string appId;
    bool isHibernated = false;
    std::string telemetryPayload;
    const Core::hresult selectionStatus = selectVictim(appId, isHibernated, telemetryPayload);
    if (Core::ERROR_NONE != selectionStatus) {
        {
            std::lock_guard<std::mutex> guard(mLock);
            mPendingEvictionType = EVICTION_TYPE_SOFT;
            mEvictionInProgress = false;
        }
        return selectionStatus;
    }
    if (appId.empty()) {
        {
            std::lock_guard<std::mutex> guard(mLock);
            mPendingEvictionType = EVICTION_TYPE_SOFT;
            mEvictionInProgress = false;
        }
        evictGuard.unlock();
        complete(false, EVICT_ERROR_NO_CANDIDATE_FOUND);
        return Core::ERROR_NONE;
    }

    {
        std::lock_guard<std::mutex> guard(mLock);
        mPendingAppId = appId;
        mPendingTelemetry = std::move(telemetryPayload);
        mPendingEvictionType = ((EVICTION_TYPE_HARD == type) || isHibernated)
            ? EVICTION_TYPE_HARD
            : EVICTION_TYPE_SOFT;
    }

    const Core::hresult status = ((EVICTION_TYPE_HARD == type) || isHibernated)
        ? mAppManager->KillApp(appId)
        : mAppManager->TerminateApp(appId);
    if (Core::ERROR_NONE != status) {
        bool completeEviction = false;
        {
            std::lock_guard<std::mutex> guard(mLock);
            if (mEvictionInProgress && (mPendingAppId == appId)) {
                mPendingAppId.clear();
                mPendingTelemetry.clear();
                mPendingEvictionType = EVICTION_TYPE_SOFT;
                mEvictionInProgress = false;
                completeEviction = true;
            }
        }
        if (completeEviction) {
            evictGuard.unlock();
            complete(false, EVICT_ERROR_TERMINATION_FAILED);
        }
    }
    return status;
}

void VictimSelectorImplementation::onAppLifecycleStateChanged(
    const string& appId, const string&, Exchange::IAppManager::AppLifecycleState newState,
    Exchange::IAppManager::AppLifecycleState, Exchange::IAppManager::AppErrorReason errorReason) {
    bool completeEviction = false;
    std::string telemetryPayload;
    PluginHost::IShell* service = nullptr;
    const bool evicted = (Exchange::IAppManager::APP_ERROR_NONE == errorReason) &&
        (Exchange::IAppManager::APP_STATE_UNLOADED == newState);
    {
        std::lock_guard<std::mutex> guard(mLock);
        completeEviction = (mPendingAppId == appId) &&
            ((Exchange::IAppManager::APP_STATE_UNLOADED == newState) || (Exchange::IAppManager::APP_ERROR_NONE != errorReason));
        if (completeEviction) {
            if (evicted && !mPendingTelemetry.empty() && (nullptr != mService) && Utils::isTelemetryMetricsEnabled()) {
                telemetryPayload = std::move(mPendingTelemetry);
                service = mService;
                service->AddRef();
            }
            mPendingAppId.clear();
            mPendingTelemetry.clear();
            mPendingEvictionType = EVICTION_TYPE_SOFT;
            mEvictionInProgress = false;
        }
    }
    if (completeEviction) {
        if (nullptr != service) {
            Exchange::ITelemetryMetrics* telemetry =
                service->QueryInterfaceByCallsign<Exchange::ITelemetryMetrics>("org.rdk.TelemetryMetrics");
            service->Release();
            if (nullptr == telemetry) {
                LOGWARN("VictimSelection telemetry skipped: TelemetryMetrics is unavailable");
            } else {
                const Core::hresult status = telemetry->PublishEvent(telemetryPayload, TELEMETRY_MARKER_VICTIM_SELECTION, true);
                telemetry->Release();
                if (Core::ERROR_NONE != status) {
                    LOGWARN("VictimSelection telemetry publishing failed for appId=%s (status=%d)", appId.c_str(), status);
                }
            }
        }
        complete(evicted, evicted ? EVICT_ERROR_NONE : EVICT_ERROR_TERMINATION_FAILED);
    }
}

void VictimSelectorImplementation::complete(bool evicted, EvictErrorReason errorCode) {
    Exchange::IVictimSelector::INotification* notification = nullptr;
    {
        std::lock_guard<std::mutex> guard(mLock);
        notification = mNotification;
        if (nullptr != notification) {
            notification->AddRef();
        }
    }
    if (nullptr != notification) {
        notification->OnEvictComplete(evicted, errorCode);
        notification->Release();
    }
}

} // namespace Plugin
} // namespace WPEFramework
