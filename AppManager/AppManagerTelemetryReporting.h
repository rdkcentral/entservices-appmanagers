/**
* If not stated otherwise in this file or this component's LICENSE
* file the following copyright and licenses apply:
*
* Copyright 2025 RDK Management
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

#include "AppManagerImplementation.h"
#include "TelemetryMarkers.h"
#include "TelemetryReportingBase.h"

namespace WPEFramework
{
namespace Plugin
{

class AppManagerTelemetryReporting : public Utils::TelemetryReportingBase
{
    public /*methods*/:
        AppManagerTelemetryReporting(const AppManagerTelemetryReporting&) = delete;
        AppManagerTelemetryReporting& operator=(const AppManagerTelemetryReporting&) = delete;
        static AppManagerTelemetryReporting& getInstance();
        void reportTelemetryData(const std::string& appId, AppManagerImplementation::CurrentAction currentAction);
        void recordLaunchTime(const std::string& appId, int launchTimeMs);
        void reportTelemetryDataOnStateChange(const string& appId, const Exchange::ILifecycleManager::LifecycleState newState, const string& appInstanceId = "", bool unexpectedTermination = false);
        // launchContext, when given, supplies AppLaunchError context for a request not yet installed in AppInfoManager.
        void reportTelemetryErrorData(const std::string& appId, AppManagerImplementation::CurrentAction currentAction, AppManagerImplementation::CurrentActionError errorCode,
            const AppInfo* launchContext = nullptr);
        void reportAppLaunchErrorTelemetry(const std::string& appId, Exchange::IAppManager::AppErrorReason errorCode);
        void reportAppLaunchErrorTelemetry(const std::string& appId, Exchange::IAppManager::AppErrorReason errorCode, const AppInfo& launchContext);
        void reportAppLaunchCompleteTelemetry(const std::string& appId);
        void reportAppPreloadCompleteTelemetry(const std::string& appId);
        void reportAppCloseCompleteTelemetry(const std::string& appId, AppManagerImplementation::CurrentAction currentAction);
        void reportAppCrashedTelemetry(const std::string& appId, const std::string& appVersion,
            Exchange::ILifecycleManager::LifecycleState lifecycleState);
        void initialize(PluginHost::IShell* service);
        void deinitialize();

    private /*methods*/:
        void publishAppLaunchError(const std::string& appId, Exchange::IAppManager::AppErrorReason errorCode, const AppInfo* context);
        void reportAppCloseErrorTelemetry(const std::string& appId, AppManagerImplementation::CurrentAction currentAction, AppManagerImplementation::CurrentActionError errorCode);
        void publishEventDirect(const std::string& appId, const JsonObject& jsonParam, const char* marker, bool verboseOnly);
        AppManagerTelemetryReporting();
        ~AppManagerTelemetryReporting();

    private /*members*/:
};

} /* namespace Plugin */
} /* namespace WPEFramework */

