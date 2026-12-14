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

#pragma once

#include "Module.h"
#include <interfaces/ILifecycleManager.h>
#include <interfaces/ILifecycleManagerState.h>
#include <interfaces/IConfiguration.h>
#include "IEventHandler.h"
#include "UtilsLogging.h"
#include "tracing/Logging.h"
#include "ApplicationContext.h"
#include <deque>
#include <map>
#include <mutex>
#include <condition_variable>

namespace WPEFramework
{
    extern thread_local bool gLifecycleManagerNotificationCallback;
    namespace Plugin
    {
        class LifecycleManagerImplementation : public Exchange::ILifecycleManager
					     , public Exchange::ILifecycleManagerState
					     , public Exchange::IConfiguration
					     , public IEventHandler
	{
            public:
                enum EventNames
                {
                    LIFECYCLE_MANAGER_EVENT_APPSTATECHANGED,
                    LIFECYCLE_MANAGER_EVENT_RUNTIME,
                    LIFECYCLE_MANAGER_EVENT_WINDOW,
                    LIFECYCLE_MANAGER_EVENT_ONFAILURE
                };

                struct PendingRespawnRequest
	        {
                    PendingRespawnRequest()
	            : mLaunchParams()
	            {
	            }

                    ApplicationLaunchParams mLaunchParams;
	        };

                class EXTERNAL Job : public Core::IDispatch
	        {
                    protected:
                                 explicit Job(LifecycleManagerImplementation *lifeCycleManagerImplementation)
                            : mLifecycleManagerImplementation(lifeCycleManagerImplementation)
	                {
                            if (mLifecycleManagerImplementation != nullptr)
	            	    {
                                mLifecycleManagerImplementation->AddRef();
                            }
                        }

                    public:
                         Job() = delete;
                         Job(const Job&) = delete;
                         Job& operator=(const Job&) = delete;
                         ~Job()
	                 {
                             if (mLifecycleManagerImplementation != nullptr)
	            	     {
                                 mLifecycleManagerImplementation->Release();
                             }
                         }

                    public:
                         static Core::ProxyType<Core::IDispatch> Create(LifecycleManagerImplementation *lifeCycleManagerImplementation)
	                 {
#ifndef  USE_THUNDER_R4
                             return (Core::proxy_cast<Core::IDispatch>(Core::ProxyType<Job>::Create(lifeCycleManagerImplementation)));
#else
                             return (Core::ProxyType<Core::IDispatch>(Core::ProxyType<Job>::Create(lifeCycleManagerImplementation)));
#endif
                         }

                         virtual void Dispatch()
	                 {
                             mLifecycleManagerImplementation->drainEvents();
                         }
                    private:
                        LifecycleManagerImplementation *mLifecycleManagerImplementation;
                };

                struct NotificationBatch
                {
                    string appId;
                    std::deque<Core::ProxyType<Core::IDispatch>> jobs;
                    uint32_t pendingJobs { 0 };
                };

                template<typename T>
                struct NotificationRegistration
                {
                    explicit NotificationRegistration(T* value)
                        : notification(value)
                    {
                        notification->AddRef();
                    }

                    ~NotificationRegistration()
                    {
                        notification->Release();
                    }

                    T* notification;
                    std::mutex lock;
                    std::condition_variable condition;
                    bool cancelled { false };
                    uint32_t inFlight { 0 };
                };

                using AppStateNotificationRegistration = NotificationRegistration<Exchange::ILifecycleManager::INotification>;
                using LifecycleStateNotificationRegistration = NotificationRegistration<Exchange::ILifecycleManagerState::INotification>;

                class EXTERNAL AppStateListenerJob : public Core::IDispatch
                {
                    protected:
                        AppStateListenerJob(LifecycleManagerImplementation* lifecycleManager,
                            const string& appId,
                            const Exchange::ILifecycleManager::LifecycleState newLifecycleState,
                            const string& errorReason,
                            const std::shared_ptr<AppStateNotificationRegistration>& registration,
                            const std::shared_ptr<NotificationBatch>& batch)
                            : mLifecycleManagerImplementation(lifecycleManager)
                            , mAppId(appId)
                            , mNewLifecycleState(newLifecycleState)
                            , mErrorReason(errorReason)
                            , mRegistration(registration)
                            , mBatch(batch)
                        {
                            if (nullptr != mLifecycleManagerImplementation)
                            {
                                mLifecycleManagerImplementation->AddRef();
                            }
                        }

                    public:
                        AppStateListenerJob() = delete;
                        AppStateListenerJob(const AppStateListenerJob&) = delete;
                        AppStateListenerJob& operator=(const AppStateListenerJob&) = delete;
                        ~AppStateListenerJob() override
                        {
                            if (mLifecycleManagerImplementation != nullptr)
                            {
                                mLifecycleManagerImplementation->Release();
                            }
                        }

                        static Core::ProxyType<Core::IDispatch> Create(LifecycleManagerImplementation* lifecycleManager,
                            const string& appId,
                            const Exchange::ILifecycleManager::LifecycleState newLifecycleState,
                            const string& errorReason,
                            const std::shared_ptr<AppStateNotificationRegistration>& registration,
                            const std::shared_ptr<NotificationBatch>& batch)
                        {
#ifndef USE_THUNDER_R4
                            return (Core::proxy_cast<Core::IDispatch>(Core::ProxyType<AppStateListenerJob>::Create(lifecycleManager, appId, newLifecycleState, errorReason, registration, batch)));
#else
                            return (Core::ProxyType<Core::IDispatch>(Core::ProxyType<AppStateListenerJob>::Create(lifecycleManager, appId, newLifecycleState, errorReason, registration, batch)));
#endif
                        }

                        void Dispatch() override
                        {
                            if ((mRegistration == nullptr) || (mLifecycleManagerImplementation == nullptr))
                            {
                                if (mLifecycleManagerImplementation != nullptr)
                                {
                                    mLifecycleManagerImplementation->completeNotificationJob(mBatch);
                                }
                                return;
                            }

                            bool deliver = false;
                            {
                                std::lock_guard<std::mutex> lock(mRegistration->lock);
                                if (!mRegistration->cancelled)
                                {
                                    ++mRegistration->inFlight;
                                    deliver = true;
                                }
                            }
                            if (deliver)
                            {
                                const bool previousCallbackContext = gLifecycleManagerNotificationCallback;
                                gLifecycleManagerNotificationCallback = true;
                                try
                                {
                                    mRegistration->notification->OnAppStateChanged(mAppId, mNewLifecycleState, mErrorReason);
                                }
                                catch (...)
                                {
                                    gLifecycleManagerNotificationCallback = previousCallbackContext;
                                    {
                                        std::lock_guard<std::mutex> lock(mRegistration->lock);
                                        --mRegistration->inFlight;
                                    }
                                    mRegistration->condition.notify_all();
                                    mLifecycleManagerImplementation->completeNotificationJob(mBatch);
                                    throw;
                                }
                                gLifecycleManagerNotificationCallback = previousCallbackContext;
                                {
                                    std::lock_guard<std::mutex> lock(mRegistration->lock);
                                    --mRegistration->inFlight;
                                }
                                mRegistration->condition.notify_all();
                            }
                            mLifecycleManagerImplementation->completeNotificationJob(mBatch);
                        }

                    private:
                        LifecycleManagerImplementation* mLifecycleManagerImplementation;
                        std::shared_ptr<AppStateNotificationRegistration> mRegistration;
                        const string mAppId;
                        const Exchange::ILifecycleManager::LifecycleState mNewLifecycleState;
                        const string mErrorReason;
                        std::shared_ptr<NotificationBatch> mBatch;
                };

                class EXTERNAL LifecycleStateListenerJob : public Core::IDispatch
                {
                    protected:
                        LifecycleStateListenerJob(LifecycleManagerImplementation* lifecycleManager,
                            const string& appId,
                            const string& appInstanceId,
                            const Exchange::ILifecycleManager::LifecycleState oldLifecycleState,
                            const Exchange::ILifecycleManager::LifecycleState newLifecycleState,
                            const string& navigationIntent,
                            const std::shared_ptr<LifecycleStateNotificationRegistration>& registration,
                            const std::shared_ptr<NotificationBatch>& batch)
                            : mLifecycleManagerImplementation(lifecycleManager)
                            , mAppId(appId)
                            , mAppInstanceId(appInstanceId)
                            , mOldLifecycleState(oldLifecycleState)
                            , mNewLifecycleState(newLifecycleState)
                            , mNavigationIntent(navigationIntent)
                            , mRegistration(registration)
                            , mBatch(batch)
                        {
                            if (mLifecycleManagerImplementation != nullptr)
                            {
                                mLifecycleManagerImplementation->AddRef();
                            }
                        }

                    public:
                        LifecycleStateListenerJob() = delete;
                        LifecycleStateListenerJob(const LifecycleStateListenerJob&) = delete;
                        LifecycleStateListenerJob& operator=(const LifecycleStateListenerJob&) = delete;
                        ~LifecycleStateListenerJob() override
                        {
                            if (mLifecycleManagerImplementation != nullptr)
                            {
                                mLifecycleManagerImplementation->Release();
                            }
                        }

                        static Core::ProxyType<Core::IDispatch> Create(LifecycleManagerImplementation* lifecycleManager,
                            const string& appId,
                            const string& appInstanceId,
                            const Exchange::ILifecycleManager::LifecycleState oldLifecycleState,
                            const Exchange::ILifecycleManager::LifecycleState newLifecycleState,
                            const string& navigationIntent,
                            const std::shared_ptr<LifecycleStateNotificationRegistration>& registration,
                            const std::shared_ptr<NotificationBatch>& batch)
                        {
#ifndef USE_THUNDER_R4
                            return (Core::proxy_cast<Core::IDispatch>(Core::ProxyType<LifecycleStateListenerJob>::Create(lifecycleManager, appId, appInstanceId, oldLifecycleState, newLifecycleState, navigationIntent, registration, batch)));
#else
                            return (Core::ProxyType<Core::IDispatch>(Core::ProxyType<LifecycleStateListenerJob>::Create(lifecycleManager, appId, appInstanceId, oldLifecycleState, newLifecycleState, navigationIntent, registration, batch)));
#endif
                        }

                        void Dispatch() override
                        {
                            if ((mRegistration == nullptr) || (mLifecycleManagerImplementation == nullptr))
                            {
                                if (mLifecycleManagerImplementation != nullptr)
                                {
                                    mLifecycleManagerImplementation->completeNotificationJob(mBatch);
                                }
                                return;
                            }

                            bool deliver = false;
                            {
                                std::lock_guard<std::mutex> lock(mRegistration->lock);
                                if (!mRegistration->cancelled)
                                {
                                    ++mRegistration->inFlight;
                                    deliver = true;
                                }
                            }
                            if (deliver)
                            {
                                const bool previousCallbackContext = gLifecycleManagerNotificationCallback;
                                gLifecycleManagerNotificationCallback = true;
                                try
                                {
                                    mRegistration->notification->OnAppLifecycleStateChanged(mAppId, mAppInstanceId, mOldLifecycleState, mNewLifecycleState, mNavigationIntent);
                                }
                                catch (...)
                                {
                                    gLifecycleManagerNotificationCallback = previousCallbackContext;
                                    {
                                        std::lock_guard<std::mutex> lock(mRegistration->lock);
                                        --mRegistration->inFlight;
                                    }
                                    mRegistration->condition.notify_all();
                                    mLifecycleManagerImplementation->completeNotificationJob(mBatch);
                                    throw;
                                }
                                gLifecycleManagerNotificationCallback = previousCallbackContext;
                                {
                                    std::lock_guard<std::mutex> lock(mRegistration->lock);
                                    --mRegistration->inFlight;
                                }
                                mRegistration->condition.notify_all();
                            }
                            mLifecycleManagerImplementation->completeNotificationJob(mBatch);
                        }

                    private:
                        LifecycleManagerImplementation* mLifecycleManagerImplementation;
                        std::shared_ptr<LifecycleStateNotificationRegistration> mRegistration;
                        const string mAppId;
                        const string mAppInstanceId;
                        const Exchange::ILifecycleManager::LifecycleState mOldLifecycleState;
                        const Exchange::ILifecycleManager::LifecycleState mNewLifecycleState;
                        const string mNavigationIntent;
                        std::shared_ptr<NotificationBatch> mBatch;
                };

                LifecycleManagerImplementation ();
                ~LifecycleManagerImplementation () override;
                LifecycleManagerImplementation (const LifecycleManagerImplementation &) = delete;
                LifecycleManagerImplementation & operator=(const LifecycleManagerImplementation &) = delete;

		BEGIN_INTERFACE_MAP(LifecycleManagerImplementation)
		INTERFACE_ENTRY(Exchange::ILifecycleManager)
                INTERFACE_ENTRY(Exchange::ILifecycleManagerState)
                INTERFACE_ENTRY(Exchange::IConfiguration)
	        END_INTERFACE_MAP

                /* ILifecycleManager methods  */
                virtual Core::hresult Register(Exchange::ILifecycleManager::INotification *notification) override;
                virtual Core::hresult Unregister(Exchange::ILifecycleManager::INotification *notification) override;
                virtual Core::hresult GetLoadedApps(const bool verbose, string& apps) override;
                virtual Core::hresult IsAppLoaded(const string& appId, bool& loaded) const override;
                virtual Core::hresult SpawnApp(const string& appId, const string& launchIntent, const Exchange::ILifecycleManager::LifecycleState targetLifecycleState, const string& runtimeConfigPayload, const string& launchArgs, string& appInstanceId, string& errorReason, bool& success) override;
                virtual Core::hresult SetTargetAppState(const string& appInstanceId, const Exchange::ILifecycleManager::LifecycleState targetLifecycleState, const string& launchIntent) override;
                virtual Core::hresult UnloadApp(const string& appInstanceId, string& errorReason, bool& success) override;
                virtual Core::hresult KillApp(const string& appInstanceId, string& errorReason, bool& success) override;
                virtual Core::hresult SendIntentToActiveApp(const string& appInstanceId, const string& intent, string& errorReason, bool& success) override;

                /* ILifecycleManagerState methods  */
                /** Register notification interface */
                virtual Core::hresult Register(Exchange::ILifecycleManagerState::INotification *notification) override;
                /** Unregister notification interface */
                virtual Core::hresult Unregister(Exchange::ILifecycleManagerState::INotification *notification) override;
		virtual Core::hresult AppReady(const string& appId) override;
		virtual Core::hresult StateChangeComplete(const string& appId, const uint32_t stateChangedId, const bool success) override;
		virtual Core::hresult CloseApp(const string& appId, const AppCloseReason closeReason) override;

                /* IConfiguration methods */
                uint32_t Configure(PluginHost::IShell* service) override;

                /* IEventHandler methods  */
                virtual void onRuntimeManagerEvent(JsonObject& data) override;
                virtual void onWindowManagerEvent(JsonObject& data) override;
                virtual void onRippleEvent(string name, JsonObject& data) override;
                virtual void onStateChangeEvent(JsonObject& data) override;

	    private: /* members */
                mutable Core::CriticalSection mAdminLock;
	        std::mutex mEventQueueLock;
                std::deque<std::pair<EventNames, JsonValue>> mEventQueue;
                bool mEventDispatchScheduled { false };
	        std::mutex mNotificationQueueLock;
	        std::map<string, std::deque<std::shared_ptr<NotificationBatch>>> mNotificationBatches;
            std::list<std::shared_ptr<AppStateNotificationRegistration>> mLifecycleManagerNotification;
            std::list<std::shared_ptr<LifecycleStateNotificationRegistration>> mLifecycleManagerStateNotification;
                std::list<std::shared_ptr<ApplicationContext>> mLoadedApplications;
                std::map<string, PendingRespawnRequest> mPendingRespawns;
                PluginHost::IShell* mService;
	    private: /* internal methods */
                bool initialize(PluginHost::IShell* service);
                void terminate();
                void dispatchEvent(EventNames, const JsonValue &params);
                void drainEvents();
                void enqueueNotificationBatch(const std::shared_ptr<NotificationBatch>& batch);
                void completeNotificationJob(const std::shared_ptr<NotificationBatch>& batch);
                void Dispatch(EventNames event, const JsonValue params);
                void submitStateChangeNotifications(const JsonObject& data, bool includeAppStateNotifications = true, bool includeLifecycleStateNotifications = true);
                void handleRuntimeManagerEvent(const JsonObject &data);
                void notifyOnFailure(const string& appInstanceId, const string& errorCode);
                void handleStateChangeEvent(const JsonObject &data);
                bool tryGetPendingRespawn(const string& appInstanceId, PendingRespawnRequest& pendingRespawn);
                void handlePendingRespawn(const PendingRespawnRequest& pendingRespawn);
                void handleWindowManagerEvent(const JsonObject &data);
                std::shared_ptr<ApplicationContext> getContext(const string& appInstanceId, const string& appId) const;
                void addStateTransitionRequest(ApplicationContext* context, std::string event);

                friend class Job;

#ifdef UNIT_TEST                
                friend class LifecycleManagerImplementationTest;
#endif
        };
    } /* namespace Plugin */
} /* namespace WPEFramework */

