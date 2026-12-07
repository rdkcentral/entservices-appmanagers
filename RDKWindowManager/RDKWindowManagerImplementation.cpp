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

#include "RDKWindowManagerImplementation.h"
#include <sys/prctl.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <mutex>
#include <boost/format.hpp>
#include <rdkwindowmanager/include/compositorcontroller.h>
#include <rdkwindowmanager/include/application.h>
#include <rdkwindowmanager/include/logger.h>
#include "UtilsJsonRpc.h"
#include "UtilsUnused.h"
#include "UtilsString.h"
#include "UtilsAppManagerTelemetry.h"

using namespace std;
using namespace RdkWindowManager;
using namespace Utils;

extern int gCurrentFramerate;
static std::atomic<bool> sRunning{true};

#define ANY_KEY                  65536
#define KEYCODE_INVALID          -1

namespace WPEFramework {
namespace Plugin {

RDKAM_DEFINE_TELEMETRY_CLIENT(WPEFramework::Plugin::RDKWindowManagerTelemetryReporting, "windowManagerBootstrapTime")

SERVICE_REGISTRATION(RDKWindowManagerImplementation, RDK_WINDOW_MANAGER_API_VERSION_NUMBER_MAJOR, RDK_WINDOW_MANAGER_API_VERSION_NUMBER_MINOR);
RDKWindowManagerImplementation* RDKWindowManagerImplementation::_instance = nullptr;

RDKWindowManagerImplementation::RDKWindowManagerImplementation()
: mAdminLock()
, mService(nullptr)
{
    LOGINFO("Create RDKWindowManagerImplementation Instance");
    RDKWindowManagerImplementation::_instance = this;
}

RDKWindowManagerImplementation::~RDKWindowManagerImplementation()
{
}

uint32_t getKeyFlag(std::string modifier)
{
    uint32_t flag = 0;

    if (0 == modifier.compare("ctrl"))
    {
        flag = RDK_WINDOW_MANAGER_FLAGS_CONTROL;
    }
    else if (0 == modifier.compare("shift"))
    {
        flag = RDK_WINDOW_MANAGER_FLAGS_SHIFT;
    }
    else if (0 == modifier.compare("alt"))
    {
        flag = RDK_WINDOW_MANAGER_FLAGS_ALT;
    }

    return flag;
}

static std::timed_mutex gRdkWindowManagerMutex;
// Upper bounds for waiting on the render thread. If it is stuck in the GPU driver, callers fail instead of wedging AppManager/LifecycleManager.
static std::atomic<int> gLockTimeoutMs{5000};
static std::atomic<int> gCreateDisplayTimeoutMs{10000};
static std::condition_variable gRequestCV;
static std::mutex gRequestMutex;
static std::thread shellThread;
static std::deque<std::shared_ptr<CreateDisplayRequest>> gCreateDisplayRequests;
static bool gNeedsScreenshot = false;
static uint8_t* gScreenshotData = nullptr;
static uint32_t gScreenshotSize = 0;
static std::string gScreenshotImageData;

CreateDisplayRequest::CreateDisplayRequest(std::string client, std::string displayName, uint32_t displayWidth, uint32_t displayHeight, bool virtualDisplayEnabled,
                                           uint32_t virtualWidth, uint32_t virtualHeight, bool topmost, bool focus, uint32_t ownerId, uint32_t groupId, std::string capabilities)
: mClient(std::move(client))
, mDisplayName(std::move(displayName))
, mDisplayWidth(displayWidth)
, mDisplayHeight(displayHeight)
, mVirtualDisplayEnabled(virtualDisplayEnabled)
, mVirtualWidth(virtualWidth)
, mVirtualHeight(virtualHeight)
, mTopmost(topmost)
, mFocus(focus)
, mResult(false)
, mOwnerId(ownerId)
, mGroupId(groupId)
, mCapabilities(std::move(capabilities))
, mState(Pending)
{
    if (0 != sem_init(&mSemaphore, 0, 0))
    {
        LOGERR("Failed to initialize semaphore: %s", strerror(errno));
    }
}

CreateDisplayRequest::~CreateDisplayRequest()
{
    if (0 != sem_destroy(&mSemaphore))
    {
        LOGERR("Failed to destroy semaphore: %s", strerror(errno));
    }
}

bool lockRdkWindowManagerMutex()
{
    if (false == gRdkWindowManagerMutex.try_lock_for(std::chrono::milliseconds(gLockTimeoutMs.load())))
    {
        LOGERR("Timed out after %d ms waiting for the compositor lock; the render thread is not releasing it", gLockTimeoutMs.load());
        return false;
    }
    return true;
}

// Holds the compositor lock for a scope; Acquired() is false if the bounded wait expired.
class WindowManagerLock
{
public:
    WindowManagerLock() : mAcquired(lockRdkWindowManagerMutex()) {}
    ~WindowManagerLock()
    {
        if (mAcquired)
        {
            gRdkWindowManagerMutex.unlock();
        }
    }
    WindowManagerLock(const WindowManagerLock&) = delete;
    WindowManagerLock& operator=(const WindowManagerLock&) = delete;
    bool Acquired() const { return mAcquired; }

private:
    const bool mAcquired;
};

static bool isClientExists(std::string client)
{
    bool exist = false;
    bool retValue = false;
    bool lockAcquired = false;

    gRequestMutex.lock();
    for (unsigned int i=0; i<gCreateDisplayRequests.size(); i++)
    {
        if (gCreateDisplayRequests[i]->mClient.compare(client) == 0)
        {
            exist = true;
            break;
        }
    }
    gRequestMutex.unlock();

    if (!exist)
    {
        std::vector<std::string> clientList;
        lockAcquired = lockRdkWindowManagerMutex();
        if (lockAcquired)
        {
            retValue = CompositorController::getClients(clientList);
            gRdkWindowManagerMutex.unlock();
            if (true == retValue)
            {
                std::string newClient(std::move(client));
                transform(newClient.begin(), newClient.end(), newClient.begin(), ::tolower);

                if (std::find(clientList.begin(), clientList.end(), newClient) != clientList.end())
                {
                    exist = true;
                }
            }
            else
            {
                LOGERR("getClients Failed");
            }
        }

    }
    return exist;
}

std::string toLower(const std::string& clientName)
{
    std::string displayName = clientName;
    std::transform(displayName.begin(), displayName.end(), displayName.begin(), [](unsigned char c){ return std::tolower(c); });
    return displayName;
}

Core::hresult RDKWindowManagerImplementation::Initialize(PluginHost::IShell* service)
{
    Core::hresult result = Core::ERROR_NONE;

    ASSERT(nullptr != service);

    mService = service;

    if (nullptr != mService)
    {
        mService->AddRef();

        std::ifstream enableVirtualDisplayFile("/tmp/enableVirtualDisplay");
        mEnableVirtualDisplay = enableVirtualDisplayFile.good();
        LOGINFO("RDKWindowManager Virtual display enabled for clients: %s", mEnableVirtualDisplay ? "true" : "false");

        char* waylandDisplay = getenv("WAYLAND_DISPLAY");
        if (NULL != waylandDisplay)
        {
            LOGINFO("RDKWindowManager WAYLAND_DISPLAY is set to: %s unsetting WAYLAND_DISPLAY", waylandDisplay);
            if (0 != unsetenv("WAYLAND_DISPLAY"))
            {
                LOGERR("Failed, unsetenv for WAYLAND_DISPLAY %s ", strerror(errno));
            }
        }
        else
        {
            LOGINFO("RDKWindowManager WAYLAND_DISPLAY is not set");
        }

        mEventListener = std::make_shared<RDKWindowManagerImplementation::RdkWindowManagerListener>(this);

        CompositorController::setEventListener(mEventListener);

        // Optional overrides (milliseconds) for the bounded waits on the render thread.
        const char* lockTimeoutEnv = getenv("RDKWINDOWMANAGER_LOCK_TIMEOUT_MS");
        const char* createDisplayTimeoutEnv = getenv("RDKWINDOWMANAGER_CREATEDISPLAY_TIMEOUT_MS");
        if (nullptr != lockTimeoutEnv && atoi(lockTimeoutEnv) > 0)
        {
            gLockTimeoutMs = atoi(lockTimeoutEnv);
        }
        if (nullptr != createDisplayTimeoutEnv && atoi(createDisplayTimeoutEnv) > 0)
        {
            gCreateDisplayTimeoutMs = atoi(createDisplayTimeoutEnv);
        }
        LOGINFO("RDKWindowManager wait bounds: lock=%d ms createDisplay=%d ms", gLockTimeoutMs.load(), gCreateDisplayTimeoutMs.load());

        enableInactivityReporting(true);

        {
            std::lock_guard<std::mutex> lock(gRequestMutex);
            sRunning = true;
        }

        static PluginHost::IShell* pluginService = nullptr;
        pluginService = mService;

        shellThread = std::thread([=]() {
            bool isRunning = true;
            gRdkWindowManagerMutex.lock();
            RdkWindowManager::initialize();
            PluginHost::ISubSystem* subSystems(pluginService->SubSystems());
            if (subSystems != nullptr)
            {
                LOGERR("setting platform and graphics");

                subSystems->Set(PluginHost::ISubSystem::PLATFORM, nullptr);
                subSystems->Set(PluginHost::ISubSystem::GRAPHICS, nullptr);
                subSystems->Release();
            }
            isRunning = sRunning;
            gRdkWindowManagerMutex.unlock();
            while (isRunning) {
                std::vector<std::shared_ptr<CreateDisplayRequest>> pendingRequests;
                bool needsScreenshot = false;

                // Wait up to one frame interval so idle rendering stays aligned with the configured framerate.
                // Fall back to ~60Hz when the configured framerate is invalid or unavailable.
                int frameTimeoutMs = 16;
                if (0 < gCurrentFramerate) {
                    frameTimeoutMs = 1000 / gCurrentFramerate;
                    if (0 >= frameTimeoutMs) {
                        frameTimeoutMs = 1;
                    }
                }

                {
                    std::unique_lock<std::mutex> lock(gRequestMutex);
                    gRequestCV.wait_for(lock, std::chrono::milliseconds(frameTimeoutMs), [] {
                        return ((false == gCreateDisplayRequests.empty()) || gNeedsScreenshot || (false == sRunning));
                    });

                    isRunning = sRunning;
                    while (false == gCreateDisplayRequests.empty())
                    {
                        std::shared_ptr<CreateDisplayRequest> request = gCreateDisplayRequests.front();
                        gCreateDisplayRequests.pop_front();
                        if (nullptr != request)
                        {
                            pendingRequests.push_back(request);
                        }
                    }

                    needsScreenshot = gNeedsScreenshot;
                    gNeedsScreenshot = false;
                }

                // Handle shutdown
                if (false == isRunning)
                {
                    for (const auto& request : pendingRequests)
                    {
                        request->mResult = false;
                        request->mState = CreateDisplayRequest::Done;
                        if (0 != sem_post(&request->mSemaphore))
                        {
                            LOGERR("Failed to release CreateDisplayRequest semaphore during shutdown: %s", strerror(errno));
                        }
                    }
                    break;
                }

                // Priority 1: Process createDisplay requests, serializing compositor mutation under gRdkWindowManagerMutex
                if (!pendingRequests.empty())
                {
                    for (const auto& request : pendingRequests)
                    {
                        // The caller may have given up waiting while this thread was rendering.
                        int expected = CreateDisplayRequest::Pending;
                        if (false == request->mState.compare_exchange_strong(expected, CreateDisplayRequest::Processing))
                        {
                            LOGWARN("Shell thread: skipping cancelled createDisplay request for client:%s", request->mClient.c_str());
                            continue;
                        }

                        LOGINFO("Shell thread: Processing createDisplay request for client:%s", request->mClient.c_str());
                        {
                            std::lock_guard<std::timed_mutex> lock(gRdkWindowManagerMutex);
                            request->mResult = CompositorController::createDisplay(request->mClient, request->mDisplayName, request->mDisplayWidth, request->mDisplayHeight, request->mVirtualDisplayEnabled, request->mVirtualWidth, request->mVirtualHeight, request->mTopmost, request->mFocus , request->mOwnerId, request->mGroupId, request->mCapabilities);
                        }
                        request->mState = CreateDisplayRequest::Done;
                        if (0 != sem_post(&request->mSemaphore))
                        {
                            LOGERR("Failed to release CreateDisplayRequest semaphore: %s", strerror(errno));
                        }
                    }
                }

                // Priority 2: Screenshot
                if (needsScreenshot)
                {
                    bool success = false;
                    {
                        std::lock_guard<std::timed_mutex> lock(gRdkWindowManagerMutex);
                        success = CompositorController::screenShot(gScreenshotData, gScreenshotSize);
                        gScreenshotImageData.clear();

                        if (success && gScreenshotData && gScreenshotSize > 0)
                        {
                            ::Utils::String::imageEncoder(gScreenshotData, gScreenshotSize, true, gScreenshotImageData);
                            free(gScreenshotData);
                            gScreenshotData = nullptr;
                            gScreenshotSize = 0;
                        }
                    }

                    if (RDKWindowManagerImplementation::_instance)
                    {
                        RDKWindowManagerImplementation::_instance->dispatchEvent(
                            RDKWindowManagerImplementation::Event::RDK_WINDOW_MANAGER_EVENT_SCREENSHOT_COMPLETE,
                            JsonValue(success));
                    }
                }

                // Priority 3: Render - ensures continuous visual updates
                {
                    // Rendering and Wayland dispatch share unsynchronized compositor/Westeros state with the API calls.
                    std::lock_guard<std::timed_mutex> lock(gRdkWindowManagerMutex);
                    RdkWindowManager::draw();
                    RdkWindowManager::update();
                }
            }
        });

        LOGINFO("RDKWindowManagerImplementation::Initialized");
        RDKAM_TELEMETRY_INIT(service);
    }
    else
    {
        LOGERR("Configure failed: service is null");
        result = Core::ERROR_GENERAL;
    }
    
    return (result);
}

Core::hresult RDKWindowManagerImplementation::Deinitialize(PluginHost::IShell* service)
{
    Core::hresult result = Core::ERROR_NONE;

    ASSERT(nullptr != service);

    if (nullptr != mService)
    {
        mService->Release();
        mService = nullptr;
    }

    {
        std::lock_guard<std::mutex> lock(gRequestMutex);
        sRunning = false;
    }
    gRequestCV.notify_all();

    if (shellThread.joinable())
    {
        shellThread.join();
    }

    gRdkWindowManagerMutex.lock();
    RdkWindowManager::deinitialize();
    gRdkWindowManagerMutex.unlock();

    std::vector<std::string> clientList;
    if (false == CompositorController::getClients(clientList))
    {
        LOGERR("getClients failed during deinitialize");
    }

    std::vector<std::string>::iterator ptr;
    for(ptr=clientList.begin();ptr!=clientList.end();ptr++)
    {
        if(false == RdkWindowManager::CompositorController::removeListener((*ptr),mEventListener))
        {
            LOGERR("removeListener failed for client=%s", (*ptr).c_str());
        }
    }

    RDKWindowManagerImplementation::_instance = nullptr;

    CompositorController::setEventListener(nullptr);
    mEventListener = nullptr;

    {
        std::lock_guard<std::mutex> lock(gRequestMutex);
        gCreateDisplayRequests.clear();
    }

    // Clean up any remaining screenshot buffer
    gRdkWindowManagerMutex.lock();
    if (gScreenshotData)
    {
        free(gScreenshotData);
        gScreenshotData = nullptr;
        gScreenshotSize = 0;
    }
    gRdkWindowManagerMutex.unlock();

    LOGINFO("RDKWindowManagerImplementation::Deinitialized");
    RDKWindowManagerTelemetryReporting::getInstance().reset();

    return (result);
}

/**
 * Register a notification callback
 */
Core::hresult RDKWindowManagerImplementation::Register(INotification *notification)
{
    ASSERT (nullptr != notification);

    mAdminLock.Lock();

    /* Make sure we can't register the same notification callback multiple times */
    if (std::find(mRDKWindowManagerNotification.begin(), mRDKWindowManagerNotification.end(), notification) == mRDKWindowManagerNotification.end())
    {
        LOGINFO("Register notification");
        mRDKWindowManagerNotification.push_back(notification);
        notification->AddRef();
    }

    mAdminLock.Unlock();

    return Core::ERROR_NONE;
}

/**
 * Unregister a notification callback
 */
Core::hresult RDKWindowManagerImplementation::Unregister(INotification *notification )
{
    Core::hresult status = Core::ERROR_GENERAL;

    ASSERT (nullptr != notification);

    mAdminLock.Lock();

    /* Make sure we can't unregister the same notification callback multiple times */
    auto itr = std::find(mRDKWindowManagerNotification.begin(), mRDKWindowManagerNotification.end(), notification);
    if (itr != mRDKWindowManagerNotification.end())
    {
        (*itr)->Release();
        LOGINFO("Unregister notification");
        mRDKWindowManagerNotification.erase(itr);
        status = Core::ERROR_NONE;
    }
    else
    {
        LOGERR("notification not found");
    }

    mAdminLock.Unlock();

    return status;
}

void RDKWindowManagerImplementation::RdkWindowManagerListener::onUserInactive(const double minutes)
{
    LOGINFO("RDKWindowManager onUserInactive event received minutes: %f", minutes);

    if ( nullptr == mRDKWindowManagerImpl )
    {
        LOGERR("mRDKWindowManagerImpl is null");
    }
    else
    {
        mRDKWindowManagerImpl->dispatchEvent(RDKWindowManagerImplementation::Event::RDK_WINDOW_MANAGER_EVENT_ON_USER_INACTIVITY, JsonValue(minutes));
    }
}

void RDKWindowManagerImplementation::RdkWindowManagerListener::onApplicationDisconnected(const std::string& client)
{
    LOGINFO("RDKWindowManager onApplicationDisconnected event received for client: %s", client.c_str());

    if (nullptr == mRDKWindowManagerImpl)
    {
        LOGERR("mRDKWindowManagerImpl is null");
    }
    else
    {
        mRDKWindowManagerImpl->dispatchEvent(RDKWindowManagerImplementation::Event::RDK_WINDOW_MANAGER_EVENT_APPLICATION_DISCONNECTED, JsonValue(client));
    }
}

void RDKWindowManagerImplementation::RdkWindowManagerListener::onReady(const std::string& client)
{
    LOGINFO("RDKWindowManager OnReady event received Client: %s", client.c_str());

    if ( nullptr == mRDKWindowManagerImpl )
    {
        LOGERR("mRDKWindowManagerImpl is null");
    }
    else
    {
        mRDKWindowManagerImpl->dispatchEvent(RDKWindowManagerImplementation::Event::RDK_WINDOW_MANAGER_EVENT_ON_READY, JsonValue(client));
    }
}

void RDKWindowManagerImplementation::RdkWindowManagerListener::onApplicationConnected(const std::string& client)
{
    LOGINFO("RDKWindowManager onApplicationConnected event received for client: %s", client.c_str());

    if (nullptr == mRDKWindowManagerImpl)
    {
        LOGERR("mRDKWindowManagerImpl is null");
    }
    else
    {
        mRDKWindowManagerImpl->dispatchEvent(RDKWindowManagerImplementation::Event::RDK_WINDOW_MANAGER_EVENT_APPLICATION_CONNECTED, JsonValue(client));
    }
}

void RDKWindowManagerImplementation::RdkWindowManagerListener::onApplicationVisible(const std::string& client)
{
    LOGINFO("RDKWindowManager onApplicationVisible event received for client: %s", client.c_str());

    if (nullptr == mRDKWindowManagerImpl)
    {
        LOGERR("mRDKWindowManagerImpl is null");
    }
    else
    {
        mRDKWindowManagerImpl->dispatchEvent(RDKWindowManagerImplementation::Event::RDK_WINDOW_MANAGER_EVENT_APPLICATION_VISIBLE, JsonValue(client));
    }
}

void RDKWindowManagerImplementation::RdkWindowManagerListener::onApplicationHidden(const std::string& client)
{
    LOGINFO("RDKWindowManager onApplicationHidden event received for client: %s", client.c_str());

    if (nullptr == mRDKWindowManagerImpl)
    {
        LOGERR("mRDKWindowManagerImpl is null");
    }
    else
    {
        mRDKWindowManagerImpl->dispatchEvent(RDKWindowManagerImplementation::Event::RDK_WINDOW_MANAGER_EVENT_APPLICATION_HIDDEN, JsonValue(client));
    }
}

void RDKWindowManagerImplementation::RdkWindowManagerListener::onApplicationFocus(const std::string& client)
{
    LOGINFO("RDKWindowManager onApplicationFocus event received for client: %s", client.c_str());

    if (nullptr == mRDKWindowManagerImpl)
    {
        LOGERR("mRDKWindowManagerImpl is null");
    }
    else
    {
        mRDKWindowManagerImpl->dispatchEvent(RDKWindowManagerImplementation::Event::RDK_WINDOW_MANAGER_EVENT_APPLICATION_FOCUS, JsonValue(client));
    }
}

void RDKWindowManagerImplementation::RdkWindowManagerListener::onApplicationBlur(const std::string& client)
{
    LOGINFO("RDKWindowManager onApplicationBlur event received for client: %s", client.c_str());

    if (nullptr == mRDKWindowManagerImpl)
    {
        LOGERR("mRDKWindowManagerImpl is null");
    }
    else
    {
        mRDKWindowManagerImpl->dispatchEvent(RDKWindowManagerImplementation::Event::RDK_WINDOW_MANAGER_EVENT_APPLICATION_BLUR, JsonValue(client));
    }
}

void RDKWindowManagerImplementation::dispatchEvent(Event event, const JsonValue &params)
{
    Core::IWorkerPool::Instance().Submit(Job::Create(this, event, params));
}

void RDKWindowManagerImplementation::Dispatch(Event event, const JsonValue params)
{
     mAdminLock.Lock();

     std::list<Exchange::IRDKWindowManager::INotification*>::const_iterator index(mRDKWindowManagerNotification.begin());

     switch(event) {
         case RDK_WINDOW_MANAGER_EVENT_ON_USER_INACTIVITY:
             while (index != mRDKWindowManagerNotification.end())
             {
                 LOGINFO("RDKWindowManager Dispatch OnUserInactivity minutes: %f", params.Double());

                 (*index)->OnUserInactivity(params.Double());
                 ++index;
             }
         break;

        case RDK_WINDOW_MANAGER_EVENT_APPLICATION_DISCONNECTED:
            while (index != mRDKWindowManagerNotification.end())
            {
                LOGINFO("RDKWindowManager Dispatch OnDisconnected client: %s", params.String().c_str());

                (*index)->OnDisconnected(params.String());
                ++index;
            }
            break;

        case RDK_WINDOW_MANAGER_EVENT_ON_READY:
             while (index != mRDKWindowManagerNotification.end())
             {
                 LOGINFO("RDKWindowManager Dispatch onReady application: %s", params.String().c_str());

                 (*index)->OnReady(params.String());
                 ++index;
             }
         break;

        case RDK_WINDOW_MANAGER_EVENT_APPLICATION_CONNECTED:
            while (index != mRDKWindowManagerNotification.end())
            {
                LOGINFO("RDKWindowManager Dispatch OnConnected application: %s", params.String().c_str());

                (*index)->OnConnected(params.String());
                ++index;
            }
            break;

        case RDK_WINDOW_MANAGER_EVENT_APPLICATION_VISIBLE:
            while (index != mRDKWindowManagerNotification.end())
            {
                LOGINFO("RDKWindowManager Dispatch onApplicationVisible application: %s", params.String().c_str());

                (*index)->OnVisible(params.String());
                ++index;
            }
            break;

        case RDK_WINDOW_MANAGER_EVENT_APPLICATION_HIDDEN:
            while (index != mRDKWindowManagerNotification.end())
            {
                LOGINFO("RDKWindowManager Dispatch onApplicationHidden application: %s", params.String().c_str());

                (*index)->OnHidden(params.String());
                ++index;
            }
            break;

        case RDK_WINDOW_MANAGER_EVENT_APPLICATION_FOCUS:
            while (index != mRDKWindowManagerNotification.end())
            {
                LOGINFO("RDKWindowManager Dispatch onApplicationFocus application: %s", params.String().c_str());

                (*index)->OnFocus(params.String());
                ++index;
            }
            break;

        case RDK_WINDOW_MANAGER_EVENT_APPLICATION_BLUR:
            while (index != mRDKWindowManagerNotification.end())
            {
                LOGINFO("RDKWindowManager Dispatch onApplicationBlur application: %s", params.String().c_str());

                (*index)->OnBlur(params.String());
                ++index;
            }
            break;

        case RDK_WINDOW_MANAGER_EVENT_SCREENSHOT_COMPLETE:
        {
            const bool success = params.Boolean();
            LOGINFO("RDKWindowManager Dispatch OnScreenshotComplete success: %s", success ? "true" : "false");
            notifyScreenshotComplete(success);
            break;
        }

         default:
             LOGWARN("Unhandled RDKWindowManager event: id=%u", event);
             break;
     }

     mAdminLock.Unlock();
}

/***
 * @brief Create the display window.
 * Creates a display for the specified client using the provided configuration parameters.
 *
 * @param clientId        : Unique identifier of the client application (e.g. "org.rdk.YouTube").
 * @param displayName     : Name to assign to the created display (e.g. "test1").
 * @param displayWidth    : Width of the display in pixels.
 * @param displayHeight   : Height of the display in pixels.
 * @param virtualDisplay  : When true, creates a virtual (off-screen) display.
 * @param virtualWidth    : Width of the virtual display in pixels.
 * @param virtualHeight   : Height of the virtual display in pixels.
 * @param ownerId         : Linux user ID (UID) associated with the client that owns the display surface.
 * @param groupId         : Linux group ID (GID) associated with the client or surfaces for access/grouping.
 * @param topmost         : When true, the display surface is rendered above all others.
 * @param focus           : When true, the display surface receives input focus on creation.
 * @return Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure.
 */
Core::hresult RDKWindowManagerImplementation::CreateDisplay(const string &clientId, const string &displayName, const uint32_t displayWidth, const uint32_t displayHeight, const bool virtualDisplay, const uint32_t virtualWidth, const uint32_t virtualHeight, const uint32_t ownerId, const uint32_t groupId, const bool topmost, const bool focus, const string &capabilities)
{
    Core::hresult status = Core::ERROR_GENERAL;
    bool result = true;

    if (clientId.empty())
    {
        LOGERR("CreateDisplay: clientId is empty");
        return status;
    }

    LOGINFO("CreateDisplay params: clientId:%s, displayName:%s, displayWidth:%u, displayHeight:%u, virtualDisplay:%d, virtualWidth:%u, virtualHeight:%u, ownerId:%u, groupId:%u, topmost:%d, focus:%d",
            clientId.c_str(), displayName.c_str(), displayWidth, displayHeight, virtualDisplay, virtualWidth, virtualHeight, ownerId, groupId, topmost, focus);
    bool effectiveVirtualDisplay = virtualDisplay;
    if (true == mEnableVirtualDisplay)
    {
        effectiveVirtualDisplay = true;
    }
    time_t displayStartTime = RDKWindowManagerTelemetryReporting::getInstance().getCurrentTimestampMs();
    result = createDisplay(clientId, displayName, displayWidth, displayHeight,
                   effectiveVirtualDisplay, virtualWidth, virtualHeight, ownerId, groupId, topmost, focus, capabilities);

    if (false == result)
    {
        LOGERR("create display failed: clientId=%s displayName=%s width=%u height=%u virtual=%d vWidth=%u vHeight=%u topmost=%d focus=%d ownerId=%u groupId=%u",
               clientId.c_str(), displayName.c_str(), displayWidth, displayHeight, virtualDisplay, virtualWidth, virtualHeight, topmost, focus, ownerId, groupId);
    }
    else
    {
        const time_t displayEndTime = RDKWindowManagerTelemetryReporting::getInstance().getCurrentTimestampMs();
        const int duration = static_cast<int>(displayEndTime - displayStartTime);
        RDKWindowManagerTelemetryReporting::getInstance().recordCreateDisplayTelemetry(clientId, duration);
        status = Core::ERROR_NONE;
    }
    return status;
}

/***
 * @brief Get the list of connected application clients.
 * Returns a list of application IDs currently connected to the window manager.
 *
 * @appsIds[out]      : Iterator over the connected app IDs (JSON-RPC serializes this as a JSON array).
 *                      Ex: ["org.rdk.youtube","org.rdk.netflix"]
 * @return Core::ERROR_NONE on success, Core::ERROR_GENERAL on error.
 */
Core::hresult RDKWindowManagerImplementation::GetApps(RPC::IStringIterator*& appsIds) const
{
    appsIds = nullptr;
    Core::hresult status = Core::ERROR_GENERAL;
    bool retValue = false;
    std::vector<std::string> clientList;
    bool lockAcquired = false;

    lockAcquired = lockRdkWindowManagerMutex();
    if (lockAcquired)
    {
        retValue = CompositorController::getClients(clientList);
        gRdkWindowManagerMutex.unlock();
    }
    else
    {
        LOGERR("Failed to acquire RDKWindowManager mutex in GetApps");
    }

    if (true == retValue)
    {
        appsIds = Core::Service<RPC::StringIterator>::Create<RPC::IStringIterator>(clientList);
        if (nullptr != appsIds)
        {
            LOGINFO("List of appsIds count: %zu", clientList.size());
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("GetApps Failed to allocate iterator");
        }
    }
    else
    {
        LOGERR("GetApps Failed");
    }

    return status;
}

/* @brief AddKeyIntercept for the client.
 * A method to intercept key events before dispatched, allowing blocking of specific keys
 *
 * @intercept[in] : JSON String format with client/callSign, keyCode, modifiers
 * @return ERROR_NONE if success , ERROR_GENERAL if failure.
 */
Core::hresult RDKWindowManagerImplementation::AddKeyIntercept(const string &intercept)
{
    Core::hresult status = Core::ERROR_GENERAL;
    JsonObject parameters;

    if (intercept.empty())
    {
        LOGERR("intercept is empty");
    }
    else
    {
        LOGINFO("intercept :%s", intercept.c_str());
        parameters.FromString(intercept);
        if (!parameters.HasLabel("keyCode"))
        {
            LOGERR("please specify keyCode");
        }
        else if (!parameters.HasLabel("client") && !parameters.HasLabel("callsign"))
        {
            LOGERR("please specify client or callsign");
        }
        else
        {
            /*optional param */
            const JsonArray modifiers = parameters.HasLabel("modifiers") ? parameters["modifiers"].Array() : JsonArray();

            const uint32_t keyCode = parameters["keyCode"].Number();
            string client = "";
            if (parameters.HasLabel("client"))
            {
                client = parameters["client"].String();
            }
            else
            {
                client = parameters["callsign"].String();
            }

            bool focusOnly = false;
            bool propagate = false;
            if (parameters.HasLabel("focusOnly"))
            {
                focusOnly = parameters["focusOnly"].Boolean();
            }
            if (parameters.HasLabel("propagate"))
            {
                propagate = parameters["propagate"].Boolean();
            }
            if (false == addKeyIntercept(keyCode, modifiers, client, focusOnly, propagate))
            {
                LOGERR("failed to add key intercept");
            }
            else
            {
                status = Core::ERROR_NONE;
            }
        }
    }
    return status;
}

/* @brief AddKeyIntercepts for the client.
 * A method to add multiple key interceptors,enabling blocking of several keys for a client
 * @clientId[in] : The client identifier (client ID, callsign, or application name)
 * @intercepts[in] : JSON String array containing keyCode, modifiers, focusOnly, propagate
 * @return ERROR_NONE if success , ERROR_GENERAL if failure.
 */
Core::hresult RDKWindowManagerImplementation::AddKeyIntercepts(const string &clientId, const string &intercepts)
{
    Core::hresult status = Core::ERROR_GENERAL;
    JsonArray keyIntercepts;

    if (clientId.empty())
    {
        LOGERR("clientId is empty");
    }
    else if (intercepts.empty())
    {
        LOGERR("intercepts is empty");
    }
    else
    {
        LOGINFO("clientId: %s, intercepts: %s", clientId.c_str(), intercepts.c_str());

        if (!keyIntercepts.FromString(intercepts))
        {
            LOGERR("failed to parse intercepts JSON array");
        }
        else
        {
            if (false == addKeyIntercepts(clientId, keyIntercepts))
            {
                LOGERR("failed to add some key intercepts due to missing parameters or wrong format");
            }
            else
            {
                status = Core::ERROR_NONE;
            }
        }
    }
    return status;
}

/* @brief RemoveKeyIntercept of the client.
 * Intercept key is removed from that client
 *
 * @clientId[in] : The client identifier
 * @keyCode[in] : The key code to remove
 * @modifiers[in] : Modifier keys like ctrl, alt, shift
 * @return ERROR_NONE if success , ERROR_GENERAL if failure.
 */
Core::hresult RDKWindowManagerImplementation::RemoveKeyIntercept(const string &clientId, uint32_t keyCode, const string &modifiers)
{
    Core::hresult status = Core::ERROR_GENERAL;

    if (clientId.empty())
    {
        LOGERR("clientId is empty");
    }
    else
    {
        LOGINFO("clientId: %s, keyCode: %u, modifiers: %s", clientId.c_str(), keyCode, modifiers.c_str());

        JsonArray modifiersArray;
        if (!modifiers.empty())
        {
            if (!modifiersArray.FromString(modifiers))
            {
                LOGERR("failed to parse modifiers JSON string: '%s'", modifiers.c_str());
                return status;
            }
        }

        if (false == removeKeyIntercept(keyCode, modifiersArray, clientId))
        {
            LOGERR("failed to remove key intercept");
        }
        else
        {
            LOGINFO("successfully removed key intercept for clientId: %s, keyCode: %u", clientId.c_str(), keyCode);
            status = Core::ERROR_NONE;
        }
    }
    return status;
}

/* @brief AddKeyListener for the client.
 * A method to handle key events ,enabling custom actions when specific keys are injected/pressed for that client
 *
 * @keyListeners[in] : JSON String format with client/callSign, keys:keyCode/nativeKeyCode,modifiers,activate.propagate
 * @return ERROR_NONE if success , ERROR_GENERAL if failure.
 */
Core::hresult RDKWindowManagerImplementation::AddKeyListener(const string &keyListeners)
{
    Core::hresult status = Core::ERROR_GENERAL;
    JsonObject parameters;

    if (keyListeners.empty())
    {
        LOGERR("keyListeners is empty");
    }
    else
    {
        LOGINFO("keyListeners :%s", keyListeners.c_str());
        parameters.FromString(keyListeners);
        if (!parameters.HasLabel("keys"))
        {
            LOGERR("please specify keys");
        }
        else if (!parameters.HasLabel("client") && !parameters.HasLabel("callsign"))
        {
            LOGERR("please specify client or callsign");
        }
        else
        {
            const JsonArray keys = parameters["keys"].Array();
            string client = "";
            if (parameters.HasLabel("client"))
            {
                client = parameters["client"].String();
            }
            else
            {
                client = parameters["callsign"].String();
            }
            if (false == addKeyListeners(client, keys))
            {
                LOGERR("failed to add key listeners");
            }
            else
            {
                status = Core::ERROR_NONE;
            }
        }
    }
    return status;
}


/* @brief RemvoeKeyListener for the client.
 * A method to remove previously added keyEvent listeners , stopping them from handling key events
 *
 * @keyListeners[in] : JSON String format with client/callSign, keys:keyCode/nativeKeyCode,modifiers
 * @return ERROR_NONE if success , ERROR_GENERAL if failure.
 */
Core::hresult RDKWindowManagerImplementation::RemoveKeyListener(const string &keyListeners)
{
    Core::hresult status = Core::ERROR_GENERAL;
    JsonObject parameters;

    if (keyListeners.empty())
    {
        LOGERR("keyListeners is empty");
    }
    else
    {
        LOGINFO("keyListeners :%s", keyListeners.c_str());
        parameters.FromString(keyListeners);
        if (!parameters.HasLabel("keys"))
        {
            LOGERR("please specify keys");
        }
        else if (!parameters.HasLabel("client") && !parameters.HasLabel("callsign"))
        {
            LOGERR("please specify client");
        }
        else
        {
            const JsonArray keys = parameters["keys"].Array();
            string client= "";
            if (parameters.HasLabel("client"))
            {
                client = parameters["client"].String();
            }
            else
            {
                client = parameters["callsign"].String();
            }
            if (false == removeKeyListeners(client, keys))
            {
                LOGERR("failed to remove key listeners");
            }
            else
            {
                status = Core::ERROR_NONE;
            }
        }
    }
    return status;
}


/* @brief InjectKey .
 * A method to programmtically simulate key events
 *
 * @keyCode[in] key to simulate , @modifiers[in] like ctrl, alt, shift
 * @return ERROR_NONE if success , ERROR_GENERAL if failure.
 */
Core::hresult RDKWindowManagerImplementation::InjectKey(uint32_t keyCode, const string &modifiers)
{
    Core::hresult status = Core::ERROR_GENERAL;
    JsonObject parameters;
    JsonArray keyModifiers = JsonArray();

    if (modifiers.empty())
    {
        LOGINFO("modifiers is empty");
    }
    else
    {
        LOGINFO("modifiers :%s", modifiers.c_str());
        parameters.FromString(modifiers);
        /* optional param */
        keyModifiers = parameters.HasLabel("modifiers") ? parameters["modifiers"].Array() : JsonArray();
    }

    if (false == injectKey(keyCode, keyModifiers))
    {
        LOGERR("failed to inject key");
    }
    else
    {
        status = Core::ERROR_NONE;
    }
    return status;
}

/* @brief GenerateKey .
 * A method to programmtically simulate mutiple key events for the client
 *
 * @keys[in] keys:keyCode,modifiers,delay , @client[in] for the client
 * @return ERROR_NONE if success , ERROR_GENERAL if failure.
 */
Core::hresult RDKWindowManagerImplementation::GenerateKey(const string& keys, const string& client)
{
    Core::hresult status = Core::ERROR_GENERAL;
    JsonObject parameters;

    if (keys.empty())
    {
        LOGERR("keys is empty");
    }
    else
    {
        LOGINFO("keys :%s", keys.c_str());
        parameters.FromString(keys);
        if (!parameters.HasLabel("keys"))
        {
            LOGERR("please specify keyInputs");
        }
        else
        {
            const JsonArray keyInputs = parameters["keys"].Array();

            if (false == generateKey(client, keyInputs))
            {
                LOGERR("failed to generate keys");
            }
            else
            {
                status = Core::ERROR_NONE;
            }
        }
    }
    return status;
}

/***
 @brief Enables the inactivity reporting feature
*
* @enable[in]         : True/False,to enable/disable the feature
* @return             : Core::<StatusCode>
*/
Core::hresult RDKWindowManagerImplementation::EnableInactivityReporting(const bool enable)
{
    Core::hresult status = Core::ERROR_GENERAL;

    LOGINFO("EnableInactivityReporting Entered");

    if (false == enableInactivityReporting(enable))
    {
        LOGERR("failed to set inactivity notification");
    }
    else
    {
        status = Core::ERROR_NONE;
    }
    return status;
}

/***
* @brief Sets the inactivity time interval
* @interval[in]      :Time interval in minutes
* @return            : Core::<StatusCode>
*/
Core::hresult RDKWindowManagerImplementation::SetInactivityInterval(const uint32_t interval)
{
    Core::hresult status = Core::ERROR_GENERAL;

    LOGINFO("SetInactivityInterval Entered");

    if (false == setInactivityInterval(interval))
    {
        LOGERR("failed to reset inactivity time");
    }
    else
    {
        status = Core::ERROR_NONE;
    }
    return status;
}

/***
* @brief ResetInactivityTime:Resets the inactivity time interval
* @return            : Core::<StatusCode>
*/
Core::hresult RDKWindowManagerImplementation::ResetInactivityTime()
{
    Core::hresult status = Core::ERROR_GENERAL;

    LOGINFO("ResetInactivityTime Entered");

    if (false == resetInactivityTime())
    {
        LOGERR("failed to reset inactivity time");
    }
    else
    {
        status = Core::ERROR_NONE;
    }
    return status;
}

/***
 * @brief Enable or disable key repeats.
 * Set the key repeat functionality for input events.
 *
 * @param[in] enable : Boolean flag to enable (true) or disable (false) key repeats.
 * @return            : Core::<StatusCode>
 */
Core::hresult RDKWindowManagerImplementation::EnableKeyRepeats(bool enable)
{
    Core::hresult status = Core::ERROR_GENERAL;
    bool lockAcquired = false;

    lockAcquired = lockRdkWindowManagerMutex();
    if (lockAcquired)
    {
        if (CompositorController::enableKeyRepeats(enable))
        {
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("Failed to enabled key repeats");
        }
        gRdkWindowManagerMutex.unlock();
    }

    return status;
}

 /***
 * @brief Get the status of key repeat functionality.
 * Retrieves whether the key repeat functionality is currently enabled or disabled.
 *
 * @param[out] keyRepeat : the key repeat status(true if enabled, false if disabled).
 * @return            : Core::<StatusCode>
 */
Core::hresult RDKWindowManagerImplementation::GetKeyRepeatsEnabled(bool &keyRepeat) const
{
    Core::hresult status = Core::ERROR_GENERAL;
    bool lockAcquired = false;

    lockAcquired = lockRdkWindowManagerMutex();
    if (lockAcquired)
    {
        if (CompositorController::getKeyRepeatsEnabled(keyRepeat))
        {
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("Failed to retrieve key repeat status");
        }
        gRdkWindowManagerMutex.unlock();
    }

    return status;
}

/***
 * @brief Enable or disable key input handling.
 * Set whether key inputs should be ignored or processed.
 *
 * @param[in] ignore : true to 'ignore' or false to 'not ignore' key inputs.
 * @return            : Core::<StatusCode>
 */
Core::hresult RDKWindowManagerImplementation::IgnoreKeyInputs(bool ignore)
{
    Core::hresult status = Core::ERROR_GENERAL;
    bool lockAcquired = false;

    lockAcquired = lockRdkWindowManagerMutex();
    if (lockAcquired)
    {
        if (CompositorController::ignoreKeyInputs(ignore))
        {
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("Failed to ignore key inputs");
        }
        gRdkWindowManagerMutex.unlock();
    }
    return status;
}

 /***
 * @brief Enable or disable input events for specified clients.
 * Controls whether input events are processed or ignored for specified clients.
 *
 * @param[in] clients : JSON String format specifying the clients for which input events should be enabled or disabled.
 *                      Example: {"clients": ["testapp"]}
 * @param[in] enable  : flag to enable (true) or disable (false) input events for the specified clients.
 * @return            : Core::<StatusCode>
 */
Core::hresult RDKWindowManagerImplementation::EnableInputEvents(const string &clients, bool enable)
{
    Core::hresult status = Core::ERROR_GENERAL;
    bool result = true;
    JsonObject parameters;

    if (clients.empty())
    {
        LOGERR("Clients parameter is empty");
        result = false;
    }

    else if (!parameters.FromString(clients))
    {
        LOGERR("Invalid JSON string in clients parameter");
        result = false;
    }

    else
    {
        const JsonArray clientArray = parameters.HasLabel("clients") ? parameters["clients"].Array() : JsonArray();
        if (false == lockRdkWindowManagerMutex())
        {
            LOGERR("EnableInputEvents: compositor busy");
            return status;
        }
        if (clientArray.Length() > 0)
        {
            for (int i = 0; i < clientArray.Length(); i++)
            {
                if (clientArray[i].Content() != JsonValue::type::STRING)
                {
                    LOGWARN("Skipping client at index %d due to invalid format", i);
                    result = false;
                    continue;
                }

                const string clientName = clientArray[i].String();

                if (clientName == "*")
                {
                    std::vector<std::string> clientList;
                    CompositorController::getClients(clientList);
                    for (const auto& client : clientList)
                    {
                        result = result && CompositorController::enableInputEvents(client, enable);
                    }
                    break;
                }
                else
                {
                    result = result && CompositorController::enableInputEvents(clientName, enable);
                }
            }
        }
        else
        {
            LOGERR("'clientArray is missing");
            result = false;
        }

        gRdkWindowManagerMutex.unlock();

        if (!result)
        {
            LOGERR("Failed to Enable/Disable input events");
        }
        else
        {
            status = Core::ERROR_NONE;
        }
    }
    return status;
}

/***
 * @brief Configure key repeat settings.
 * Allows enabling or disabling key repeat functionality and setting the initial delay and repeat interval.
 *
 * @param[in] input     : Specifies the type of input device for the configuration.
 * @param[in] keyConfig : JSON String format specifying the key repeat configuration.
 *                        Example: {"input": "keyboard","keyConfig": "{\"enabled\":true,\"initialDelay\":500,\"repeatInterval\":100}}
 *
 * @return            : Core::<StatusCode>
 */
Core::hresult RDKWindowManagerImplementation::KeyRepeatConfig(const string &input, const string &keyConfig)
{
    Core::hresult status = Core::ERROR_GENERAL;
    bool enabled = false;
    int32_t initialDelay = 0;
    int32_t repeatInterval = 0;

    JsonObject config;
    config.FromString(keyConfig);

    if (!input.empty() && input != "default" && input != "keyboard")
    {
        LOGERR("Unsupported input type: %s", input.c_str());
    }
    else if (!config.HasLabel("enabled"))
    {
        LOGERR("Missing 'enabled' parameter in keyConfig");
    }
    else if (!config.HasLabel("initialDelay"))
    {
        LOGERR("Missing 'initialDelay' parameter in keyConfig");
    }
    else if (!config.HasLabel("repeatInterval"))
    {
        LOGERR("Missing 'repeatInterval' parameter in keyConfig");
    }
    else
    {
        enabled = config["enabled"].Boolean();
        initialDelay = config["initialDelay"].Number();
        repeatInterval = config["repeatInterval"].Number();

        if (lockRdkWindowManagerMutex())
        {
            CompositorController::setKeyRepeatConfig(enabled, initialDelay, repeatInterval);
            gRdkWindowManagerMutex.unlock();
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("KeyRepeatConfig: compositor busy");
        }
    }

    return status;
}

/**
 * @brief Sets focus to the specified client application.
 * Sets the focus to the application identified by the given client ID.
 * This allows the specified application to receive input events and be brought to the foreground,
 * provided it exists in the active client list.
 *
 * @param[in] client/appInstanceId: Client/Application instance ID as a plain string
 *
 * @return           : Core::<StatusCode> (Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure)
 */
Core::hresult RDKWindowManagerImplementation::SetFocus(const string &client)
{
    Core::hresult status = Core::ERROR_GENERAL;
    bool lockAcquired = false;
    bool ret = false;

    if(client.empty())
    {
        LOGERR("SetFocus: client is empty");
    }
    else
    {
        LOGINFO("SetFocus: client :%s", client.c_str());

        lockAcquired = lockRdkWindowManagerMutex();

        if (false == lockAcquired)
        {
            LOGERR("SetFocus: compositor busy, focus not changed for '%s'", client.c_str());
            return status;
        }

        ret = RdkWindowManager::CompositorController::setFocus(client);
        if(true == ret)
        {
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("SetFocus: Failed to set focus to '%s'", client.c_str());
        }

        if (lockAcquired)
        {
            gRdkWindowManagerMutex.unlock();
        }
    }
    return status;
}

/**
 * @brief Sets the visibility of the specified client with given appInstanceId or name.
 *
 * This function controls the visibility of the client identified by its appInstanceId/name.
 *
 * @param[in] client            : client name or Application instance ID
 * @param[in] visible           : boolean indicating the visibility status: `true` for visible, `false` for hide.
 * @return    Core::<StatusCode>: Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure
 */
Core::hresult RDKWindowManagerImplementation::SetVisible(const std::string &client, bool visible)
{
    Core::hresult status = Core::ERROR_GENERAL;
    bool lockAcquired = false;

    if (client.empty())
    {
        LOGERR("SetVisible: client is empty");
    }
    else
    {
        lockAcquired = lockRdkWindowManagerMutex();
        if (false == lockAcquired)
        {
            LOGERR("SetVisible: compositor busy, visibility not changed for '%s'", client.c_str());
            return status;
        }
        if (true == RdkWindowManager::CompositorController::setVisibility(client, visible))
        {
            LOGINFO("SetVisible: client:%s visible:%d", client.c_str(), visible);
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("SetVisible: Failed to set focus to '%s' visible:%d", client.c_str(), visible);
        }

        if (lockAcquired)
        {
            gRdkWindowManagerMutex.unlock();
        }
    }
    return status;
}

/**
 * @brief Gets the visibility of the specified client with given appInstanceId or name.
 *
 * This function reads the visibility of the client identified by its appInstanceId/name.
 *
 * @param[in] client            : client name or Application instance ID
 * @param[out] visible          : boolean indicating the visibility status: `true` for visible, `false` for hide.
 * @return    Core::<StatusCode>: Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure
 */
Core::hresult RDKWindowManagerImplementation::GetVisibility(const std::string &client, bool &visible)
{
    Core::hresult status = Core::ERROR_GENERAL;
    bool lockAcquired = false;

    if (client.empty())
    {
        LOGERR("GetVisibility: client is empty");
    }
    else
    {
        lockAcquired = lockRdkWindowManagerMutex();
        if (false == lockAcquired)
        {
            LOGERR("GetVisibility: compositor busy for '%s'", client.c_str());
            return status;
        }
        if (true == RdkWindowManager::CompositorController::getVisibility(client, visible))
        {
            LOGINFO("GetVisibility: client:%s visible:%d", client.c_str(), visible);
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("GetVisibility: Failed to get visibility of client '%s'", client.c_str());
        }

        if (lockAcquired)
        {
            gRdkWindowManagerMutex.unlock();
        }
    }
    return status;
}

/***
 * @brief Create the display window.
 * Creates a display for the specified client using the configuration parameters.
 *
 * @client[in]        : client/callsign, Ex: westerostest, org.rdk.YouTube
 * @displayName[in]   : Optional - Name of the display
 * @displayWidth[in]  : Optional - width of the creating display
 * @displayHeight[in] : Optional - height of the creating display
 * @virtualDisplay[in]: Optional - virtual display is required or not
 * @virtualWidth[in]  : Optional - width of the virtual display
 * @virtualHeight[in] : Optional - height of the virtual display
 * @ownerId[in]       : Optional - owner identifier for the display
 * @groupId[in]       : Optional - group identifier for the display
 * @topmost[in]       : Optional - topmost is required or not true/false
 * @focus[in]         : Optional - focus is required or not
 * @return            : Optional - true/false
 */
bool RDKWindowManagerImplementation::createDisplay(const string& client, const string& displayName, const uint32_t displayWidth, const uint32_t displayHeight, const bool virtualDisplay, const uint32_t virtualWidth, const uint32_t virtualHeight, const uint32_t ownerId, const uint32_t groupId, const bool topmost, const bool focus, const string& capabilities)
{
    bool ret = false;

    if (!isClientExists(client))
    {
        std::shared_ptr<CreateDisplayRequest> request;

        // Step 1: Check that the shell thread is still running, then queue the request under lock
        {
            std::lock_guard<std::mutex> lock(gRequestMutex);
            if (!sRunning)
            {
                LOGERR("createDisplay: system is shutting down, request rejected for client: %s", client.c_str());
                return false;
            }
            request = std::make_shared<CreateDisplayRequest>(client, displayName, displayWidth, displayHeight, virtualDisplay, virtualWidth, virtualHeight, topmost, focus, ownerId, groupId, capabilities);
            gCreateDisplayRequests.push_back(request);
        }
        gRequestCV.notify_one();

        // Step 2: wait WITHOUT holding the lock for the shell thread to process the request.
        // The wait is bounded: a render thread stuck in the GPU driver must not wedge the caller.
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        const int timeoutMs = gCreateDisplayTimeoutMs.load();
        deadline.tv_sec += timeoutMs / 1000;
        deadline.tv_nsec += static_cast<long>(timeoutMs % 1000) * 1000000L;
        if (deadline.tv_nsec >= 1000000000L)
        {
            deadline.tv_sec += 1;
            deadline.tv_nsec -= 1000000000L;
        }

        int waitResult;
        do
        {
            waitResult = sem_timedwait(&request->mSemaphore, &deadline);
        } while (-1 == waitResult && EINTR == errno);

        if (-1 == waitResult && ETIMEDOUT == errno)
        {
            int expected = CreateDisplayRequest::Pending;
            if (request->mState.compare_exchange_strong(expected, CreateDisplayRequest::Cancelled))
            {
                {
                    std::lock_guard<std::mutex> lock(gRequestMutex);
                    gCreateDisplayRequests.erase(std::remove(gCreateDisplayRequests.begin(), gCreateDisplayRequests.end(), request), gCreateDisplayRequests.end());
                }
                LOGERR("createDisplay: shell thread did not pick up the request within %d ms, cancelled for client: %s", timeoutMs, client.c_str());
                return false;
            }
            // Already being processed: the compositor is being created, so the outcome must be awaited.
            LOGWARN("createDisplay: request for client %s is being processed, waiting for completion", client.c_str());
            while (-1 == sem_wait(&request->mSemaphore) && EINTR == errno)
            {
            }
        }
        else if (-1 == waitResult)
        {
            LOGERR("CreateDisplayRequest: sem_timedwait failed: %s", strerror(errno));
        }
        ret = request->mResult;
        LOGINFO("createDisplay: request processed for client: %s, result: %d", client.c_str(), ret);

        // Step 3: addListener under gRdkWindowManagerMutex to serialize with other compositor operations
        if (ret)
        {
            bool lockAcquired = lockRdkWindowManagerMutex();
            if (lockAcquired)
            {
                if (false == RdkWindowManager::CompositorController::addListener(client, mEventListener))
                {
                    LOGERR("CompositorController::addListener Failed");
                }
                gRdkWindowManagerMutex.unlock();
            }
        }
    }
    else
    {
        LOGERR("create display rejected: client already exists clientId=%s", client.c_str());
    }

    return ret;
}

bool RDKWindowManagerImplementation::enableInactivityReporting(const bool enable)
{
    bool lockAcquired = false;

    lockAcquired = lockRdkWindowManagerMutex();
    if (lockAcquired)
    {
       RdkWindowManager::CompositorController::enableInactivityReporting(enable);
       gRdkWindowManagerMutex.unlock();
    }
    return true;
}

bool RDKWindowManagerImplementation::addKeyIntercept(const uint32_t& keyCode, const JsonArray& modifiers, const string& client, const bool& focusOnly, const bool &propagate)
{
    uint32_t flags = 0;
    for (unsigned int i=0; i<modifiers.Length(); i++) {
        flags |= getKeyFlag(modifiers[i].String());
    }
    bool ret = false;
    if (false == lockRdkWindowManagerMutex())
    {
        LOGERR("addKeyIntercept: compositor busy");
        return false;
    }
    LOGINFO("addKeyIntercept: focusOnly - %d  propagate - %d ",focusOnly, propagate);
    ret = RdkWindowManager::CompositorController::addKeyIntercept(client, keyCode, flags, focusOnly, propagate);
    gRdkWindowManagerMutex.unlock();
    return ret;
}

bool RDKWindowManagerImplementation::addKeyIntercepts(const string& clientId, const JsonArray& intercepts)
{
    bool allSucceeded = true;
    bool atleastOneProcessed = false;
    for (unsigned int i=0; i<intercepts.Length(); i++)
    {
        if (!(intercepts[i].Content() == JsonValue::type::OBJECT))
        {
            LOGWARN("ignoring entry %d due to wrong format",i+1);
            continue;
        }
        const JsonObject& interceptEntry = intercepts[i].Object();
        if (!interceptEntry.HasLabel("keyCode"))
        {
            LOGWARN("ignoring entry %d due to missing keyCode parameter",i+1);
            continue;
        }

        const uint32_t keyCode = interceptEntry["keyCode"].Number();
        const JsonArray modifiers = interceptEntry.HasLabel("modifiers") ? interceptEntry["modifiers"].Array() : JsonArray();

        bool focusOnly = false;
        bool propagate = false;
        if (interceptEntry.HasLabel("focusOnly"))
        {
            focusOnly = interceptEntry["focusOnly"].Boolean();
        }
        if (interceptEntry.HasLabel("propagate"))
        {
            propagate = interceptEntry["propagate"].Boolean();
        }

        LOGINFO("addKeyIntercepts: keyCode - %u, focusOnly - %d, propagate - %d", keyCode, focusOnly, propagate);
        bool result = addKeyIntercept(keyCode, modifiers, clientId, focusOnly, propagate);
        if (result)
        {
            atleastOneProcessed = true;
        }
        else
        {
            LOGWARN("Failed to add key intercept for keyCode: %d", keyCode);
            allSucceeded = false;
        }
    }
    
    return atleastOneProcessed && allSucceeded;
}

bool RDKWindowManagerImplementation::removeKeyIntercept(const uint32_t& keyCode, const JsonArray& modifiers, const string& client)
{
    uint32_t flags = 0;
    for (unsigned int i=0; i<modifiers.Length(); i++)
    {
        flags |= getKeyFlag(modifiers[i].String());
    }
    bool ret = false;
    if (false == lockRdkWindowManagerMutex())
    {
        LOGERR("removeKeyIntercept: compositor busy");
        return false;
    }
    ret = RdkWindowManager::CompositorController::removeKeyIntercept(client, keyCode, flags);
    gRdkWindowManagerMutex.unlock();
    return ret;
}

bool RDKWindowManagerImplementation::addKeyListeners(const string& client, const JsonArray& keys)
{
    if (false == lockRdkWindowManagerMutex())
    {
        LOGERR("addKeyListeners: compositor busy");
        return false;
    }

    bool result = true;

    for (unsigned int i=0; i<keys.Length(); i++)
    {
        result = false;
        const JsonObject& keyInfo = keys[i].Object();

        if (keyInfo.HasLabel("keyCode") && keyInfo.HasLabel("nativeKeyCode"))
        {
            LOGERR("keyCode and nativeKeyCode can't be set both at the same time");
        }
        else if (keyInfo.HasLabel("keyCode") || keyInfo.HasLabel("nativeKeyCode"))
        {
            uint32_t keyCode = 0;

            if (keyInfo.HasLabel("keyCode"))
            {
                std::string keystring = keyInfo["keyCode"].String();
                if (keystring.compare("*") == 0)
                {
                    keyCode = ANY_KEY;
                }
                else
                {
                    keyCode = keyInfo["keyCode"].Number();
                }
            }
            else
            {
                std::string keystring = keyInfo["nativeKeyCode"].String();
                if (keystring.compare("*") == 0)
                {
                    keyCode = ANY_KEY;
                }
                else
                {
                    keyCode = keyInfo["nativeKeyCode"].Number();
                }
            }
            const JsonArray modifiers = keyInfo.HasLabel("modifiers") ? keyInfo["modifiers"].Array() : JsonArray();
            uint32_t flags = 0;
            for (unsigned int i=0; i<modifiers.Length(); i++)
            {
                flags |= getKeyFlag(modifiers[i].String());
            }
            std::map<std::string, RdkWindowManagerData> properties;
            if (keyInfo.HasLabel("activate"))
            {
                bool activate = keyInfo["activate"].Boolean();
                properties["activate"] = activate;
            }
            if (keyInfo.HasLabel("propagate"))
            {
                bool propagate = keyInfo["propagate"].Boolean();
                properties["propagate"] = propagate;
            }

            if (keyInfo.HasLabel("keyCode"))
            {
                result = RdkWindowManager::CompositorController::addKeyListener(client, keyCode, flags, properties);
            }
            else
            {
                result = RdkWindowManager::CompositorController::addNativeKeyListener(client, keyCode, flags, properties);
            }
        }
        else
        {
            LOGERR("Neither keyCode nor nativeKeyCode provided");
        }

        if (result == false)
        {
            break;
        }
    }
    gRdkWindowManagerMutex.unlock();
    return result;
}

bool RDKWindowManagerImplementation::removeKeyListeners(const string& client, const JsonArray& keys)
{
    if (false == lockRdkWindowManagerMutex())
    {
        LOGERR("removeKeyListeners: compositor busy");
        return false;
    }

    bool result = true;

    for (unsigned int i=0; i<keys.Length(); i++)
    {
        result = false;
        const JsonObject& keyInfo = keys[i].Object();

        if (keyInfo.HasLabel("keyCode") && keyInfo.HasLabel("nativeKeyCode"))
        {
            LOGERR("keyCode and nativeKeyCode can't be set both at the same time");
        }
        else if (keyInfo.HasLabel("keyCode") || keyInfo.HasLabel("nativeKeyCode"))
        {
            uint32_t keyCode = 0;
            if (keyInfo.HasLabel("keyCode"))
            {
                std::string keystring = keyInfo["keyCode"].String();
                if (keystring.compare("*") == 0)
                {
                    keyCode = ANY_KEY;
                }
                else
                {
                    keyCode = keyInfo["keyCode"].Number();
                }
            }
            else
            {
                std::string keystring = keyInfo["nativeKeyCode"].String();
                if (keystring.compare("*") == 0)
                {
                    keyCode = ANY_KEY;
                }
                else
                {
                    keyCode = keyInfo["nativeKeyCode"].Number();
                }
            }

            const JsonArray modifiers = keyInfo.HasLabel("modifiers") ? keyInfo["modifiers"].Array() : JsonArray();
            uint32_t flags = 0;
            for (unsigned int i=0; i<modifiers.Length(); i++) {
                flags |= getKeyFlag(modifiers[i].String());
            }

            if (keyInfo.HasLabel("keyCode"))
            {
                result = RdkWindowManager::CompositorController::removeKeyListener(client, keyCode, flags);
            }
            else
            {
                result = RdkWindowManager::CompositorController::removeNativeKeyListener(client, keyCode, flags);
            }
        }
        else
        {
            LOGERR("Neither keyCode nor nativeKeyCode provided");
        }

        if (result == false)
        {
            break;
        }
    }
    gRdkWindowManagerMutex.unlock();
    return result;
}

bool RDKWindowManagerImplementation::injectKey(const uint32_t& keyCode, const JsonArray& modifiers)
{
    bool ret = false;
    uint32_t flags = 0;
    for (unsigned int i=0; i<modifiers.Length(); i++)
    {
        flags |= getKeyFlag(modifiers[i].String());
    }
    if (false == lockRdkWindowManagerMutex())
    {
        LOGERR("injectKey: compositor busy");
        return false;
    }
    ret = RdkWindowManager::CompositorController::injectKey(keyCode, flags);
    gRdkWindowManagerMutex.unlock();
    return ret;
}

bool RDKWindowManagerImplementation::generateKey(const string& client, const JsonArray& keyInputs)
{
    bool ret = false;
    for (unsigned int i=0; i<keyInputs.Length(); i++)
    {
        const JsonObject& keyInputInfo = keyInputs[i].Object();
        uint32_t keyCode = 0, flags = 0;
        std::string virtualKey("");
        bool lockAcquired = false;

        if (keyInputInfo.HasLabel("key"))
        {
            virtualKey = keyInputInfo["key"].String();
        }
        else if (keyInputInfo.HasLabel("keyCode"))
        {
            keyCode = keyInputInfo["keyCode"].Number();
            const JsonArray modifiers = keyInputInfo.HasLabel("modifiers") ? keyInputInfo["modifiers"].Array() : JsonArray();
            for (unsigned int k=0; k<modifiers.Length(); k++) {
            flags |= getKeyFlag(modifiers[k].String());
            }
        }
        else
        {
            continue;
        }
        const uint32_t delay = keyInputInfo["delay"].Number();
        if(delay)
        {
            sleep(delay);
        }
        std::string keyClient = keyInputInfo.HasLabel("client")? keyInputInfo["client"].String(): client;
        if (keyClient.empty())
        {
            keyClient = keyInputInfo.HasLabel("callsign")? keyInputInfo["callsign"].String(): "";
        }
        lockAcquired = lockRdkWindowManagerMutex();
        if (lockAcquired)
        {
            bool targetFound = false;
            if (keyClient != "")
            {
                std::vector<std::string> clientList;
                RdkWindowManager::CompositorController::getClients(clientList);
                std::transform(keyClient.begin(), keyClient.end(), keyClient.begin(), ::tolower);
                if (std::find(clientList.begin(), clientList.end(), keyClient) != clientList.end())
                {
                    targetFound = true;
                }
            }
            if (targetFound || keyClient == "")
            {
                ret = RdkWindowManager::CompositorController::generateKey(keyClient, keyCode, flags, std::move(virtualKey));
            }
            gRdkWindowManagerMutex.unlock();
        }
    }
    return ret;
}

bool RDKWindowManagerImplementation::setInactivityInterval(const uint32_t interval)
{
    bool lockAcquired = false;

    lockAcquired = lockRdkWindowManagerMutex();
    if (false == lockAcquired)
    {
        LOGERR("RDKWindowManager unable to set inactivity interval: compositor busy");
        return false;
    }
    try
    {
        RdkWindowManager::CompositorController::setInactivityInterval((double)interval);
        LOGINFO("RDKWindowManager setInactivity for Interval:%d",interval);
    }
    catch (...)
    {
        LOGERR("RDKWindowManager unable to set inactivity interval  ");
    }
    if (lockAcquired)
    {
        gRdkWindowManagerMutex.unlock();
    }
    return true;
}

bool RDKWindowManagerImplementation::resetInactivityTime()
{
    bool lockAcquired = false;

    lockAcquired = lockRdkWindowManagerMutex();
    if (false == lockAcquired)
    {
        LOGERR("RDKWindowManager unable to reset inactivity time: compositor busy");
        return false;
    }
    try
    {
        RdkWindowManager::CompositorController::resetInactivityTime();
        LOGINFO("RDKWindowManager inactivity time reset");
    }
    catch (...)
    {
        LOGERR("RDKWindowManager unable to reset inactivity time  ");
    }
    if (lockAcquired)
    {
        gRdkWindowManagerMutex.unlock();
    }
    return true;
}

 /***
 * @brief Get the renderer status of the application.
 *
 * This function retrieves the rendering status of the application or client
 *
 * @param[in] client            : client name or Application instance ID
 * @param[out] status           : boolean the render status: `true` got first frame else `false`.
 * @return    Core::<StatusCode>: Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure
 */
Core::hresult RDKWindowManagerImplementation::RenderReady(const string& client,bool &status) const
{
    Core::hresult retStatus  = Core::ERROR_GENERAL;
    bool lockAcquired = false;

    if(client.empty())
    {
        LOGERR("RenderReady: client is empty");
    }
    else
    {
        lockAcquired = lockRdkWindowManagerMutex();
        if (false == lockAcquired)
        {
            LOGERR("RenderReady: compositor busy for '%s'", client.c_str());
            return retStatus;
        }
        status = RdkWindowManager::CompositorController::renderReady(client);

        if (lockAcquired)
        {
            gRdkWindowManagerMutex.unlock();
        }
        retStatus  = Core::ERROR_NONE;
    }
    return retStatus ;
}

/***
 * @brief enable/disable render of the specified client with given appInstanceId or name.
 *
 * This function controls the display render  of the client identified by its appInstanceId/name.
 *
 * @param[in] client            : client name or Application instance ID
 * @param[in] enable            : boolean the enable: `true` for enable the render, `false` for disable the render.
 * @return    Core::<StatusCode>: Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure
 */
Core::hresult RDKWindowManagerImplementation::EnableDisplayRender(const string& client, bool enable)
{
    Core::hresult retStatus = Core::ERROR_GENERAL;
    bool lockAcquired = false;
    if(client.empty())
    {
        LOGERR("EnableDisplayRender: client is empty");
    }
    else
    {
        lockAcquired = lockRdkWindowManagerMutex();
        if (false == lockAcquired)
        {
            LOGERR("EnableDisplayRender: compositor busy for '%s'", client.c_str());
            return retStatus;
        }
        if (true == RdkWindowManager::CompositorController::enableDisplayRender(client, enable))
        {
            retStatus = Core::ERROR_NONE;
            LOGINFO("RDKWindowManager enableDisplayRender for client %s enable= %d", client.c_str(), enable);
        }
        else
        {
            LOGERR("Failed to enable Display Render");
        }

        if (lockAcquired)
        {
            gRdkWindowManagerMutex.unlock();
        }
    }
    return retStatus;
}

/***
 * @brief Get the last keyinformation.
 *
 * This function retrieves information about the last key info including key code, modifiers, and timestamp.
 *
 * @param[out] keyCode            : Returns the key code of the last pressed key
 * @param[out] modifiers          : Returns the modifiers flags of the last pressed key
 * @param[out] timestampInSeconds : Returns the timestamp of the last key press in seconds
 * @return    Core::hresult       : Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure
 */
Core::hresult RDKWindowManagerImplementation::GetLastKeyInfo(uint32_t &keyCode, uint32_t &modifiers, uint64_t &timestampInSeconds) const
{
    Core::hresult retStatus = Core::ERROR_NONE;
    
    LOGINFO("RDKWindowManager GetLastKeyInfo called");

    WindowManagerLock compositorLock;
    if (false == compositorLock.Acquired())
    {
        LOGERR("GetLastKeyInfo: compositor busy");
        return Core::ERROR_GENERAL;
    }
    if (RdkWindowManager::CompositorController::getLastKeyPress(keyCode, modifiers, timestampInSeconds))
    {
        LOGINFO("GetLastKeyInfo successful - keyCode: %u, modifiers: %u, timestamp: %llu", keyCode, modifiers, timestampInSeconds);
    }
    else
    {
        LOGERR("GetLastKeyInfo failed");
        retStatus = Core::ERROR_GENERAL;
    }
    
    return retStatus;
}


/**
 * @brief Sets the zOrder of the specified client with given clientId or name.
 *
 * This function controls the zOrder of the client identified by its clientId/name.
 *
 * @param[in] client            : client name or Application instance ID
 * @param[in] zOrder           : integer zorder of an app
 * @return    Core::<StatusCode>: Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure
 */
Core::hresult RDKWindowManagerImplementation::SetZOrder(const string &clientId, int32_t zOrder)
{
    Core::hresult status = Core::ERROR_GENERAL;
    bool lockAcquired = false;

    if (clientId.empty())
    {
        LOGERR("SetZOrder: clientId is empty");
    }
    else
    {
        lockAcquired = lockRdkWindowManagerMutex();
        if (false == lockAcquired)
        {
            LOGERR("SetZOrder: compositor busy, zOrder not changed for '%s'", clientId.c_str());
            return status;
        }
        if (true == RdkWindowManager::CompositorController::setZorder(clientId, zOrder))
        {
            LOGINFO("SetZOrder: client:%s zOrder:%d", clientId.c_str(), zOrder);
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("SetZOrder: Failed to set ZOrder to '%s' zorder:%d", clientId.c_str(), zOrder);
        }

        if (lockAcquired)
        {
            gRdkWindowManagerMutex.unlock();
        }
    }
    return status;
}

/**
 * @brief Gets the zOrder of the specified client with given clientId or name.
 *
 * This function retrieves the zOrder of the client identified by its clientId/name.
 *
 * @param[in] clientId            : client name or Application instance ID
 * @param[out] zOrder           : integer zorder of an app
 * @return    Core::<StatusCode>: Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure
 */
Core::hresult RDKWindowManagerImplementation::GetZOrder(const string &clientId, int32_t &zOrder)
{
    Core::hresult status = Core::ERROR_GENERAL;
    bool lockAcquired = false;

    if (clientId.empty())
    {
        LOGERR("GetZOrder: clientId is empty");
    }
    else
    {
        lockAcquired = lockRdkWindowManagerMutex();
        if (false == lockAcquired)
        {
            LOGERR("GetZOrder: compositor busy for '%s'", clientId.c_str());
            return status;
        }
        if (true == RdkWindowManager::CompositorController::getZOrder(clientId, zOrder))
        {
            LOGINFO("GetZOrder: client:%s zOrder:%d", clientId.c_str(), zOrder);
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("GetZOrder: Failed to get ZOrder for '%s' ", clientId.c_str());
        }
        if (lockAcquired)
        {
            gRdkWindowManagerMutex.unlock();
        }
    }
    return status;
}

/**
 * @brief Starts the VNC server to allow remote desktop access.
 *
 * This method starts the internal VNC server on the configured port (default 5900),
 * enabling remote clients to connect and view/control the compositor's output.
 * If the server is already running, this call has no additional effect.
 *
 * @return    : Core::<StatusCode> (Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure)
 */
Core::hresult RDKWindowManagerImplementation::StartVncServer()
{
    Core::hresult status = Core::ERROR_GENERAL;
    bool lockAcquired = lockRdkWindowManagerMutex();
    if (false == lockAcquired)
    {
        LOGERR("StartVncServer: compositor busy");
        return status;
    }

    bool ret = RdkWindowManager::CompositorController::startVncServer();
    if (ret)
    {
        status = Core::ERROR_NONE;
    }
    else
    {
        LOGERR("Failed to start VNC server");
    }

    if (lockAcquired)
    {
        gRdkWindowManagerMutex.unlock();
    }

    return status;
}

/**
 * @brief Stops the VNC server if it is running.
 *
 * This method stops the running VNC server and releases any associated resources.
 * If the server is not active, this call has no effect.
 *
 * @return    : Core::<StatusCode> (Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure)
 */
Core::hresult RDKWindowManagerImplementation::StopVncServer()
{
    Core::hresult status = Core::ERROR_GENERAL;
    bool lockAcquired = lockRdkWindowManagerMutex();
    if (false == lockAcquired)
    {
        LOGERR("StopVncServer: compositor busy");
        return status;
    }

    bool ret = RdkWindowManager::CompositorController::stopVncServer();
    if (ret)
    {
        status = Core::ERROR_NONE;
    }
    else
    {
        LOGERR("Failed to stop VNC server");
    }

    if (lockAcquired)
    {
        gRdkWindowManagerMutex.unlock();
    }

    return status;
}

/**
 * @brief Gets the name of the currently focused application.
 *
 * @param[out] client: the identifier of the currently focused application
 * @return    : Core::hresult (Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure)
 */
Core::hresult RDKWindowManagerImplementation::GetFocused(string &client) const
{
    Core::hresult status = Core::ERROR_GENERAL;

    bool lockAcquired = lockRdkWindowManagerMutex();
    if (false == lockAcquired)
    {
        LOGERR("GetFocused: compositor busy");
        return status;
    }

    bool ret = RdkWindowManager::CompositorController::getFocused(client);
    if (ret)
    {
        status = Core::ERROR_NONE;
    }
    else
    {
        LOGERR("GetFocused: Failed to retrieve focused client");
    }

    if (lockAcquired)
    {
        gRdkWindowManagerMutex.unlock();
    }

    return status;
}

/**
 * @brief Captures a screenshot of the current compositor output.
 *
 * This method initiates a screenshot capture. The actual capture is performed asynchronously
 * in the shellThread, and the OnScreenshotComplete event is triggered when done with the
 * base64 encoded image data.
 *
 * @return    : Core::<StatusCode> (Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure)
 */
Core::hresult RDKWindowManagerImplementation::GetScreenshot()
{
    Core::hresult status = Core::ERROR_NONE;

    {
        WindowManagerLock compositorLock;
        if (false == compositorLock.Acquired())
        {
            LOGERR("GetScreenshot: compositor busy");
            return Core::ERROR_GENERAL;
        }
        // Reset previous screenshot data if any
        if (gScreenshotData)
        {
            free(gScreenshotData);
            gScreenshotData = nullptr;
            gScreenshotSize = 0;
        }
    }

    {
        std::lock_guard<std::mutex> lock(gRequestMutex);
        gNeedsScreenshot = true;
    }

    gRequestCV.notify_one();

    LOGINFO("Screenshot request queued");

    return status;
}

Core::hresult RDKWindowManagerImplementation::SetAlias(const string& clientId, const string& alias)
{
    Core::hresult status = Core::ERROR_GENERAL;

    if (clientId.empty())
    {
        LOGERR("SetAlias: clientId is empty");
        return status;
    }

    if (alias.empty())
    {
        LOGERR("SetAlias: alias is empty");
        return status;
    }

    const bool lockAcquired = lockRdkWindowManagerMutex();
    if (lockAcquired)
    {
        if (true == RdkWindowManager::CompositorController::setAlias(clientId, alias))
        {
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("SetAlias: Failed to set alias for clientId '%s'", clientId.c_str());
        }

        gRdkWindowManagerMutex.unlock();
    }

    return status;
}

void RDKWindowManagerImplementation::notifyScreenshotComplete(bool success)
{
    std::string imageData;
    {
        WindowManagerLock compositorLock;
        if (compositorLock.Acquired())
        {
            imageData = gScreenshotImageData;
        }
        else
        {
            LOGERR("notifyScreenshotComplete: compositor busy, screenshot data not available");
        }
    }

    LOGINFO("Screenshot capture %s, imageData size: %zu bytes", success ? "succeeded" : "failed", imageData.length());

    for (auto* notification : mRDKWindowManagerNotification)
    {
        notification->OnScreenshotComplete(success, imageData);
    }
}

/**
 * @brief Shows or hides the splash screen.
 *
 * When show is true, displays the splash screen via the window manager.
 * When show is false, hides the splash screen.
 *
 * @return    : Core::hresult (Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure)
 */
Core::hresult RDKWindowManagerImplementation::ShowSplashScreen(const bool show)
{
    Core::hresult status = Core::ERROR_GENERAL;

    LOGINFO("ShowSplashScreen: show=%s", show ? "true" : "false");

    bool lockAcquired = lockRdkWindowManagerMutex();
    if (false == lockAcquired)
    {
        LOGERR("ShowSplashScreen: compositor busy");
        return status;
    }

    bool ret = false;
    if (show)
    {
        ret = RdkWindowManager::CompositorController::showSplashScreen(180);
        if (true == ret)
        {
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("ShowSplashScreen: Failed to show splash screen");
        }
    }
    else
    {
        ret = RdkWindowManager::CompositorController::hideSplashScreen();
        if (true == ret)
        {
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("ShowSplashScreen: Failed to hide splash screen");
        }
    }

    if (lockAcquired)
    {
        gRdkWindowManagerMutex.unlock();
    }

    return status;
}
/**
 * @brief Sets the bounds (position and size) of the specified client.
 *
 * @param[in] clientId  : client name or application instance ID
 * @param[in] x         : x coordinate of the client window
 * @param[in] y         : y coordinate of the client window
 * @param[in] width     : width of the client window in pixels
 * @param[in] height    : height of the client window in pixels
 * @return    Core::<StatusCode>: Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure
 */
Core::hresult RDKWindowManagerImplementation::SetBounds(const string& clientId, const uint32_t x, const uint32_t y, const uint32_t width, const uint32_t height)
{
    Core::hresult status = Core::ERROR_GENERAL;

    if (clientId.empty())
    {
        LOGERR("SetBounds: clientId is empty");
        return status;
    }

    const bool lockAcquired = lockRdkWindowManagerMutex();
    if (lockAcquired)
    {
        if (true == RdkWindowManager::CompositorController::setBounds(clientId, x, y, width, height))
        {
            LOGINFO("SetBounds: client:%s x:%u y:%u width:%u height:%u", clientId.c_str(), x, y, width, height);
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("SetBounds: Failed to set bounds for client '%s'", clientId.c_str());
        }

        gRdkWindowManagerMutex.unlock();
    }

    return status;
}

/**
 * @brief Gets the bounds (position and size) of the specified client.
 *
 * @param[in]  clientId : client name or application instance ID
 * @param[out] x        : x coordinate of the client window
 * @param[out] y        : y coordinate of the client window
 * @param[out] width    : width of the client window in pixels
 * @param[out] height   : height of the client window in pixels
 * @return    Core::<StatusCode>: Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure
 */
Core::hresult RDKWindowManagerImplementation::GetBounds(const string& clientId, uint32_t& x, uint32_t& y, uint32_t& width, uint32_t& height) const
{
    Core::hresult status = Core::ERROR_GENERAL;

    if (clientId.empty())
    {
        LOGERR("GetBounds: clientId is empty");
        return status;
    }

    const bool lockAcquired = lockRdkWindowManagerMutex();
    if (lockAcquired)
    {
        if (true == RdkWindowManager::CompositorController::getBounds(clientId, x, y, width, height))
        {
            LOGINFO("GetBounds: client:%s x:%u y:%u width:%u height:%u", clientId.c_str(), x, y, width, height);
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("GetBounds: Failed to get bounds for client '%s'", clientId.c_str());
        }

        gRdkWindowManagerMutex.unlock();
    }

    return status;
}

/**
 * @brief Sets the scale of the specified client.
 *
 * @param[in] clientId : client name or application instance ID
 * @param[in] scaleX   : horizontal scale factor
 * @param[in] scaleY   : vertical scale factor
 * @return    Core::<StatusCode>: Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure
 */
Core::hresult RDKWindowManagerImplementation::SetScale(const string& clientId, const double scaleX, const double scaleY)
{
    Core::hresult status = Core::ERROR_GENERAL;

    if (clientId.empty())
    {
        LOGERR("SetScale: clientId is empty");
        return status;
    }

    const bool lockAcquired = lockRdkWindowManagerMutex();
    if (lockAcquired)
    {
        if (true == RdkWindowManager::CompositorController::setScale(clientId, scaleX, scaleY))
        {
            LOGINFO("SetScale: client:%s scaleX:%f scaleY:%f", clientId.c_str(), scaleX, scaleY);
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("SetScale: Failed to set scale for client '%s'", clientId.c_str());
        }

        gRdkWindowManagerMutex.unlock();
    }

    return status;
}

/**
 * @brief Gets the scale of the specified client.
 *
 * @param[in]  clientId : client name or application instance ID
 * @param[out] scaleX   : horizontal scale factor
 * @param[out] scaleY   : vertical scale factor
 * @return    Core::<StatusCode>: Core::ERROR_NONE on success, Core::ERROR_GENERAL on failure
 */
Core::hresult RDKWindowManagerImplementation::GetScale(const string& clientId, double& scaleX, double& scaleY) const
{
    Core::hresult status = Core::ERROR_GENERAL;

    if (clientId.empty())
    {
        LOGERR("GetScale: clientId is empty");
        return status;
    }

    const bool lockAcquired = lockRdkWindowManagerMutex();
    if (lockAcquired)
    {
        if (true == RdkWindowManager::CompositorController::getScale(clientId, scaleX, scaleY))
        {
            LOGINFO("GetScale: client:%s scaleX:%f scaleY:%f", clientId.c_str(), scaleX, scaleY);
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("GetScale: Failed to get scale for client '%s'", clientId.c_str());
        }

        gRdkWindowManagerMutex.unlock();
    }

    return status;
}

} /* namespace Plugin */
} /* namespace WPEFramework */
