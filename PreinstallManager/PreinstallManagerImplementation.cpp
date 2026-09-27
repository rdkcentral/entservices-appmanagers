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

#include <chrono>
#include <cerrno>
#include <fstream>
#include <sstream>

#include "PreinstallManagerImplementation.h"


namespace WPEFramework
{
    namespace Plugin
    {

    SERVICE_REGISTRATION(PreinstallManagerImplementation, 1, 0);
    PreinstallManagerImplementation *PreinstallManagerImplementation::_instance = nullptr;

    PreinstallManagerImplementation::PreinstallManagerImplementation()
                : mAdminLock(), mAppPreinstallDirectory(""),
                    mConfigFileName(""),
                    mEnabledFactoryReset(""),
                    mPreinstallManagerNotifications(), mCurrentservice(nullptr),
          mPreinstallState(State::NOT_STARTED), mInstallThread()
    {
        LOGINFO("Create PreinstallManagerImplementation Instance");
        if (nullptr == PreinstallManagerImplementation::_instance)
        {
            PreinstallManagerImplementation::_instance = this;
        }
    }

    PreinstallManagerImplementation *PreinstallManagerImplementation::getInstance()
    {
        return _instance;
    }

    PreinstallManagerImplementation::~PreinstallManagerImplementation()
    {
        LOGINFO("Delete PreinstallManagerImplementation Instance");

        if (mInstallThread.joinable())
        {
            if (mInstallThread.get_id() == std::this_thread::get_id())
                mInstallThread.detach();
            else
                mInstallThread.join();
        }

        _instance = nullptr;
        if (nullptr != mCurrentservice)
        {
            mCurrentservice->Release();
            mCurrentservice = nullptr;
        }
    }

    /**
     * Register a notification callback
     */
    Core::hresult PreinstallManagerImplementation::Register(Exchange::IPreinstallManager::INotification *notification)
    {
        ASSERT(nullptr != notification);

        mAdminLock.Lock();

        if (std::find(mPreinstallManagerNotifications.begin(), mPreinstallManagerNotifications.end(), notification) == mPreinstallManagerNotifications.end())
        {
            LOGINFO("Register notification");
            mPreinstallManagerNotifications.push_back(notification);
            notification->AddRef();
        }

        mAdminLock.Unlock();

        return Core::ERROR_NONE;
    }

    /**
     * Unregister a notification callback
     */
    Core::hresult PreinstallManagerImplementation::Unregister(Exchange::IPreinstallManager::INotification *notification)
    {
        Core::hresult status = Core::ERROR_GENERAL;

        ASSERT(nullptr != notification);

        mAdminLock.Lock();

        auto itr = std::find(mPreinstallManagerNotifications.begin(), mPreinstallManagerNotifications.end(), notification);
        if (itr != mPreinstallManagerNotifications.end())
        {
            (*itr)->Release();
            LOGINFO("Unregister notification");
            mPreinstallManagerNotifications.erase(itr);
            status = Core::ERROR_NONE;
        }
        else
        {
            LOGERR("notification not found");
        }

        mAdminLock.Unlock();

        return status;
    }

    /**
     * Initialize the implementation with the current service
     */
    uint32_t PreinstallManagerImplementation::Configure(PluginHost::IShell* service)
    {
        uint32_t result = Core::ERROR_GENERAL;
        if (service != nullptr)
        {
            mCurrentservice = service;
            mCurrentservice->AddRef();
            PreinstallManagerImplementation::Configuration config;
            config.FromString(service->ConfigLine());
            if (!config.appPreinstallDirectory.Value().empty())
            {
                mAppPreinstallDirectory = config.appPreinstallDirectory.Value();
            }
            LOGINFO("appPreinstallDirectory=%s", mAppPreinstallDirectory.c_str());
            if (!config.configFileName.Value().empty())
            {
                mConfigFileName = config.configFileName.Value();
            }
            LOGINFO("configFileName=%s", mConfigFileName.c_str());
            if (!config.enabledFactoryReset.Value().empty())
            {
                mEnabledFactoryReset = config.enabledFactoryReset.Value();
            }
            LOGINFO("enabledFactoryReset=%s", mEnabledFactoryReset.c_str());
            result = Core::ERROR_NONE;
            LOGINFO("PreinstallManagerImplementation service configured successfully");
        }
        else
        {
            LOGERR("Configure failed: service is null");
        }

        return result;
    }

    void PreinstallManagerImplementation::dispatchEvent(EventNames event, const JsonObject &params)
    {
        Core::IWorkerPool::Instance().Submit(Job::Create(this, event, params));
    }

    void PreinstallManagerImplementation::Dispatch(EventNames event, const JsonObject params)
    {
        switch (event)
        {
        case PREINSTALL_MANAGER_ONPREINSTALLATIONCOMPLETE:
        {
            LOGINFO("Sending OnPreinstallationComplete event");
            mAdminLock.Lock();
            for (auto notification : mPreinstallManagerNotifications)
            {
                notification->OnPreinstallationComplete();
                LOGTRACE();
            }
            mAdminLock.Unlock();
            break;
        }
        default:
            LOGERR("Unknown event: %d", static_cast<int>(event));
            break;
        }
    }

    /**
     * Send OnPreinstallationComplete event to all registered listeners
     */
    void PreinstallManagerImplementation::sendOnPreinstallationCompleteEvent()
    {
        mAdminLock.Lock();
        const bool hasNotifications = !mPreinstallManagerNotifications.empty();
        mAdminLock.Unlock();
        if (hasNotifications)
        {
            LOGINFO("Dispatching OnPreinstallationComplete event");
            JsonObject eventDetails; // OnPreinstallationComplete doesn't need any params
            dispatchEvent(PREINSTALL_MANAGER_ONPREINSTALLATIONCOMPLETE, eventDetails);
        }
    }

    Core::hresult PreinstallManagerImplementation::createPackageManagerObject(Exchange::IPackageInstaller*& packageInstaller)
    {
        Core::hresult status = Core::ERROR_GENERAL;
        packageInstaller = nullptr;

        if (nullptr == mCurrentservice)
        {
            LOGERR("mCurrentservice is null");
        }
        else if (nullptr == (packageInstaller = mCurrentservice->QueryInterfaceByCallsign<WPEFramework::Exchange::IPackageInstaller>("org.rdk.AppPackageManager")))
        {
            LOGERR("QueryInterfaceByCallsign failed for org.rdk.AppPackageManager");
        }
        else
        {
            LOGINFO("created PackageInstaller Object\n");
            status = Core::ERROR_NONE;
        }
        return status;
    }

    void PreinstallManagerImplementation::releasePackageManagerObject(Exchange::IPackageInstaller*& packageInstaller)
    {
        if (packageInstaller)
        {
            packageInstaller->Release();
            packageInstaller = nullptr;
        }
    }

    //compare package versions
    bool PreinstallManagerImplementation::isNewerVersion(const std::string &v1, const std::string &v2)
    {
        // Strip at first '-' or '+'
        std::string::size_type pos1 = std::min(v1.find('-'), v1.find('+'));
        std::string::size_type pos2 = std::min(v2.find('-'), v2.find('+'));

        std::string base1 = (pos1 == std::string::npos) ? v1 : v1.substr(0, pos1);
        std::string base2 = (pos2 == std::string::npos) ? v2 : v2.substr(0, pos2);

        auto parseVersion = [](const std::string& version, int& major, int& minor, int& patch, int& build) -> bool {
            if (version.empty() || version.front() == '.' || version.back() == '.')
            {
                return false;
            }
            std::istringstream versionStream(version);
            std::string token;
            int components[4] = {0, 0, 0, 0};
            size_t count = 0;

            while (std::getline(versionStream, token, '.'))
            {
                if ((4 <= count) || token.empty())
                {
                    return false;
                }

                std::istringstream tokenStream(token);
                int value = 0;
                char extra = '\0';

                if (!(tokenStream >> value) || (tokenStream >> extra) || (0 > value))
                {
                    return false;
                }

                components[count++] = value;
            }

            if (3 > count)
            {
                return false;
            }

            major = components[0];
            minor = components[1];
            patch = components[2];
            build = components[3];
            return true;
        };

        int maj1 = 0, min1 = 0, patch1 = 0, build1 = 0;
        int maj2 = 0, min2 = 0, patch2 = 0, build2 = 0;

        if (false == parseVersion(base1, maj1, min1, patch1, build1))
        {
            LOGERR("Version string '%s' is not in valid format", v1.c_str());
            return false;
        }

        if (false == parseVersion(base2, maj2, min2, patch2, build2))
        {
            LOGERR("Version string '%s' is not in valid format", v2.c_str());
            return false;
        }

        if (maj1 != maj2)
            return maj1 > maj2;
        if (min1 != min2)
            return min1 > min2;
        if (patch1 != patch2)
            return patch1 > patch2;
        if (build1 != build2)
            return build1 > build2;

        return false; // equal
    }

    // bool packageWgtExists(const std::string& folderPath) //required??
    // {
    //     std::string packageWgtPath = folderPath + "/package.wgt";
    //     struct stat st;
    //     return (stat(packageWgtPath.c_str(), &st) == 0) && S_ISREG(st.st_mode);
    // }

    /**
     * Traverse the preinstall directory and populate the list of packages to be preinstalled,
     * also fetches the package details
     */
    bool PreinstallManagerImplementation::readPreinstallDirectory(Exchange::IPackageInstaller* packageInstaller, std::list<PackageInfo> &packages)
    {
        ASSERT(nullptr != packageInstaller);
        DIR *dir = opendir(mAppPreinstallDirectory.c_str());
        if (!dir)
        {
            LOGINFO("Failed to open directory: %s errno=%d", mAppPreinstallDirectory.c_str(), errno);
            return false;
        }

        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL)
        {
            std::string filename(entry->d_name);

            // Skip "." and ".."
            if (filename == "." || filename == "..")
                continue;

            std::string filepath = mAppPreinstallDirectory + "/" + filename;

            PackageInfo packageInfo;
            packageInfo.fileLocator = filepath;
            LOGDBG("Found package folder: %s", filepath.c_str());
            if (packageInstaller->GetConfigForPackage(packageInfo.fileLocator, packageInfo.packageId, packageInfo.version, packageInfo.runtimeConfigPayload) == Core::ERROR_NONE)
            {
                LOGINFO("Found package: %s, version: %s", packageInfo.packageId.c_str(), packageInfo.version.c_str());
            }
            else
            {
                LOGINFO("Skipping invalid package file: %s", filename.c_str());
                packageInfo.installStatus = "SKIPPED: getConfig failed for [" + filename + "]";
                // continue; -> so that it is printed as skipped and not go undetected
            }
            packages.push_back(std::move(packageInfo));
        }

        closedir(dir);
        return true;
    }

    string PreinstallManagerImplementation::getFailReason(FailReason reason) {
        switch (reason) {
            case FailReason::SIGNATURE_VERIFICATION_FAILURE : return "SIGNATURE_VERIFICATION_FAILURE";
            case FailReason::PACKAGE_MISMATCH_FAILURE : return "PACKAGE_MISMATCH_FAILURE";
            case FailReason::INVALID_METADATA_FAILURE : return "INVALID_METADATA_FAILURE";
            case FailReason::PERSISTENCE_FAILURE : return "PERSISTENCE_FAILURE";
            default: return "NONE";
        }
    }

    void PreinstallManagerImplementation::installPackages(std::list<PackageInfo> preinstallPackages)
    {
        Exchange::IPackageInstaller* packageInstaller = nullptr;
        mAdminLock.Lock();
        mPreinstallState = State::IN_PROGRESS;
        mAdminLock.Unlock();

        if (Core::ERROR_NONE != createPackageManagerObject(packageInstaller))
        {
            LOGERR("Failed to create PackageManagerObject for install");
            mAdminLock.Lock();
            mPreinstallState = State::COMPLETED;
            mAdminLock.Unlock();
            sendOnPreinstallationCompleteEvent();
            return;
        }

        auto installStart = std::chrono::steady_clock::now();
        bool installError = false;
        size_t failedApps = 0;
        const size_t totalApps = preinstallPackages.size();
        size_t pkgIndex = 0;

        for (auto &pkg : preinstallPackages)
        {
            const size_t currentPkg = pkgIndex + 1;
            if ((pkg.packageId.empty() || pkg.version.empty() || pkg.fileLocator.empty()))
            {
                LOGERR("Skipping invalid package with empty fields: %s", pkg.fileLocator.empty() ? "NULL" : pkg.fileLocator.c_str());
                if (pkg.installStatus.empty())
                {
                    pkg.installStatus = "FAILED: empty fields";
                }
                pkg.fileLocator = pkg.fileLocator.empty() ? "NULL" : pkg.fileLocator;
                pkg.packageId = pkg.packageId.empty() ? pkg.fileLocator : pkg.packageId;
                pkg.version = pkg.version.empty() ? "NULL" : pkg.version;
                failedApps++;
                ++pkgIndex;
                continue;
            }

            LOGINFO("Installing package: %s, version: %s", pkg.packageId.c_str(), pkg.version.c_str());


            FailReason failReason;
            Exchange::IPackageInstaller::IKeyValueIterator* additionalMetadata = nullptr;
            Core::hresult installResult = packageInstaller->Install(pkg.packageId, additionalMetadata, pkg.fileLocator, failReason);

            if (installResult != Core::ERROR_NONE)
            {
                LOGERR("Failed to install package [%zu/%zu]: %s version=%s failReason=%s", currentPkg, totalApps, pkg.packageId.c_str(), pkg.version.c_str(), getFailReason(failReason).c_str());
                installError = true;
                failedApps++;
                pkg.installStatus = "FAILED: reason " + getFailReason(failReason);
                ++pkgIndex;
                continue;
            }

            LOGINFO("Successfully installed package [%zu/%zu]: %s version=%s", currentPkg, totalApps, pkg.packageId.c_str(), pkg.version.c_str());
            pkg.installStatus = "SUCCESS";
            ++pkgIndex;
        }

        const auto installEnd = std::chrono::steady_clock::now();
        const auto installDuration = std::chrono::duration_cast<std::chrono::seconds>(installEnd - installStart).count();
        const auto installDurationMs = std::chrono::duration_cast<std::chrono::milliseconds>(installEnd - installStart).count();
        LOGDBG("Process completed in %lld seconds (%lld ms)", installDuration, installDurationMs);
        LOGINFO("Installation summary: %zu/%zu packages installed successfully. %zu apps failed.", totalApps - failedApps, totalApps, failedApps);
        for (const auto &pkg : preinstallPackages)
        {
            LOGINFO("Package: %s [version:%s]............status:[ %s ]", pkg.packageId.c_str(), pkg.version.c_str(), pkg.installStatus.c_str());
        }

        releasePackageManagerObject(packageInstaller);

        if (installError)
        {
            LOGWARN("Preinstall completed with failures");
        }
        /*
         * Ordering of the completion event vs. the COMPLETED state (fixes "pure virtual method called"
         * seen in L0 and the stale-state race reported in review):
         *
         * 1. Queue the completion job BEFORE publishing COMPLETED. Job::Create() takes a reference on
         *    this object. Once COMPLETED is visible, the owner (or a test) may Release() the object; if
         *    the job were created afterwards it could AddRef an object whose destructor is already
         *    running, and the worker pool would then call into a partially destroyed object.
         * 2. Hold mAdminLock across queuing AND publishing. Dispatch() takes the same lock before it
         *    notifies listeners, so the job cannot deliver OnPreinstallationComplete until COMPLETED is
         *    set. Listeners therefore never observe IN_PROGRESS after being told preinstall finished,
         *    and an immediate StartPreinstall() from the callback is not rejected as "still running".
         *    dispatchEvent() only submits to the worker pool and does not take mAdminLock, so no
         *    self-deadlock is possible here.
         */
        mAdminLock.Lock();
        sendOnPreinstallationCompleteEvent();
        mPreinstallState = State::COMPLETED;
        mAdminLock.Unlock();
    }

    bool PreinstallManagerImplementation::readPreinstalledUpdateExclusionList(std::set<std::string> &exclusionList)
    {
        LOGINFO("Reading preinstalled update exclusion list");
        exclusionList.clear();
        if (mConfigFileName.empty())
        {
            LOGINFO("configFileName is empty; skipping exclusion list load (exclusion list empty)");
            return true;
        }
        const char *const storePath = mConfigFileName.c_str();
        std::ifstream input(storePath);
        if (input.is_open())
        {
            std::ostringstream contents;
            contents << input.rdbuf();
            JsonObject settings;
            if (input.bad() || !settings.FromString(contents.str()))
            {
                LOGERR("Failed to read package manager store: %s", storePath);
                return false;
            }

            const char *const key = "PreinstalledUpdateExclusionList";
            if (settings.HasLabel(key))
            {
                if (Core::JSON::Variant::type::STRING != settings[key].Content())
                {
                    LOGERR("Invalid PreinstalledUpdateExclusionList value in %s", storePath);
                    return false;
                }
                std::istringstream appIds(settings[key].String());
                std::string appId;
                while (appIds >> appId)
                {
                    LOGINFO("Adding appId to exclusion list: %s", appId.c_str());
                    exclusionList.insert(appId);
                }
                if (exclusionList.empty())
                {
                    LOGINFO("Exclusion list empty: %s value is empty or whitespace in %s", key, storePath);
                }
            }
            else
            {
                LOGINFO("Exclusion list empty: key %s not found in %s", key, storePath);
            }
        }
        else if (ENOENT != errno)
        {
            LOGERR("Failed to open package manager store: %s errno=%d", storePath, errno);
            return false;
        }
        else
        {
            LOGINFO("Exclusion list empty: store file %s does not exist", storePath);
        }
        LOGINFO("Successfully read preinstalled update exclusion list");
        return true;
    }

    /*
     * @brief Checks the preinstall directory for packages to be preinstalled and installs them as needed.
     * @Params[in]  : bool forceInstall
     * @Params[out] : None
     * @return      : Core::hresult
     */
    Core::hresult PreinstallManagerImplementation::StartPreinstall(bool forceInstall)
    {
        Core::hresult result = Core::ERROR_GENERAL;
        bool shouldJoinPreviousThread = false;
        Exchange::IPackageInstaller* packageInstaller = nullptr;
        mAdminLock.Lock();
        ++mStartPreinstallCount;
        LOGINFO("Starting preinstall: forceInstall=%d", forceInstall);
        if (mInstallThread.joinable())
        {
            if (mPreinstallState != State::COMPLETED)
            {
                mAdminLock.Unlock();
                LOGWARN("Preinstall is already in progress");
                return result;
            }
            shouldJoinPreviousThread = true;
        }
        else if (mPreinstallState == State::IN_PROGRESS)
        {
            mAdminLock.Unlock();
            LOGWARN("Preinstall is already in progress");
            return result;
        }
        mAdminLock.Unlock();

        if (shouldJoinPreviousThread)
        {
            mInstallThread.join();
        }

        LOGINFO("Create PackageManager object for preinstall listing");
        if (Core::ERROR_NONE != createPackageManagerObject(packageInstaller))
        {
            LOGERR("Failed to create PackageManager object for preinstall listing");
            return result;
        }
        ASSERT(nullptr != packageInstaller);

        // read the preinstall directory and populate packages
        std::list<PackageInfo> preinstallPackages; // all apps in preinstall directory
        if (!readPreinstallDirectory(packageInstaller, preinstallPackages))
        {
            LOGERR("Failed to read preinstall directory: path=%s errno=%d", mAppPreinstallDirectory.c_str(), errno);
            releasePackageManagerObject(packageInstaller);
            return result;
        }

        // Check if the packages list is empty
        if (preinstallPackages.empty())
        {
            LOGINFO("No packages to preinstall. Sending OnPreinstallationComplete event");
            mAdminLock.Lock();
            mPreinstallState = State::COMPLETED;
            mAdminLock.Unlock();
            releasePackageManagerObject(packageInstaller);
            sendOnPreinstallationCompleteEvent();
            result = Core::ERROR_NONE;
            return result;
        }

        std::set<std::string> exclusionList;
        bool factoryResetMarkerPresent = false;
        if (mEnabledFactoryReset.empty())
        {
            LOGINFO("enabledFactoryReset is empty; skipping factory reset marker check");
        }
        else
        {
            factoryResetMarkerPresent = Core::File(mEnabledFactoryReset).Exists();
        }

        if (factoryResetMarkerPresent)
        {
            LOGINFO("Factory reset marker present: %s, skipping exclusion list read (exclusion list empty)", mEnabledFactoryReset.c_str());
        }
        else if (!readPreinstalledUpdateExclusionList(exclusionList))
        {
            LOGWARN("Failed to read exclusion list from %s; proceeding with preinstall without exclusions (exclusion list empty)", mConfigFileName.c_str());
            exclusionList.clear();
        }
        if (exclusionList.empty())
        {
            LOGINFO("Exclusion list is empty: forceInstall=%d -> %s", forceInstall,
                    forceInstall ? "all packages will be force installed" : "filtering by installed version only");
        }
        LOGINFO("Exclusion list size: %zu, isEmpty: %d, forceInstall: %d", exclusionList.size(),!exclusionList.empty(), forceInstall);
        if (!forceInstall || !exclusionList.empty())
        {
            LOGINFO("Checking preinstall packages: forceInstall=%d exclusionListSize=%zu", forceInstall, exclusionList.size());
            Exchange::IPackageInstaller::IPackageIterator *packageList = nullptr;

            // fetch installed packages
            Core::hresult listResult = packageInstaller->ListPackages(packageList);
            if (listResult != Core::ERROR_NONE || packageList == nullptr)
            {
                 LOGERR("ListPackages failed or package list is null for preinstall check");
                if (packageList != nullptr)
                {
                    packageList->Release();
                    packageList = nullptr;
                }
                releasePackageManagerObject(packageInstaller);
                return result;
            }

            WPEFramework::Exchange::IPackageInstaller::Package package;
            std::unordered_map<std::string, std::string> existingApps; // packageId -> version

            while (packageList->Next(package))
            {
                if (InstallState::INSTALLED == package.state)
                {
                    existingApps[package.packageId] = package.version;
                }
            }

            packageList->Release();
            packageList = nullptr;

            // filter to-be-installed apps
            for (auto toBeInstalledApp = preinstallPackages.begin(); toBeInstalledApp != preinstallPackages.end(); /* skip */)
            {
                const bool isAppOnExclusionList = exclusionList.find(toBeInstalledApp->packageId) != exclusionList.end();
                const auto existingApp = existingApps.find(toBeInstalledApp->packageId);
                const bool isInstalled = existingApp != existingApps.end();
                const bool isNewer = isInstalled && isNewerVersion(toBeInstalledApp->version, existingApp->second);
                const bool shouldInstall = !isInstalled || (!isAppOnExclusionList && (forceInstall || isNewer));

                if (!shouldInstall)
                {
                    LOGINFO("Skipping preinstall package: %s version=%s installedVersion=%s forceInstall=%d excluded=%d installed=%d newer=%d",
                            toBeInstalledApp->packageId.c_str(), toBeInstalledApp->version.c_str(),
                            isInstalled ? existingApp->second.c_str() : "NONE",
                            forceInstall, isAppOnExclusionList, isInstalled, isNewer);
                    toBeInstalledApp = preinstallPackages.erase(toBeInstalledApp); // advances automatically
                }
                else
                {
                    if (!isInstalled)
                    {
                        LOGINFO("Preinstall action: NEW INSTALL package=%s version=%s",
                                toBeInstalledApp->packageId.c_str(), toBeInstalledApp->version.c_str());
                    }
                    else
                    {
                        const std::string &installedVersion = existingApp->second;
                        const char *action = "REINSTALL";
                        if (isNewer)
                        {
                            action = "UPGRADE";
                        }
                        else if (isNewerVersion(installedVersion, toBeInstalledApp->version))
                        {
                            action = "DOWNGRADE";
                        }
                        LOGINFO("Preinstall action: %s package=%s installedVersion=%s preinstallVersion=%s forceInstall=%d",
                                action, toBeInstalledApp->packageId.c_str(), installedVersion.c_str(),
                                toBeInstalledApp->version.c_str(), forceInstall);
                    }
                    ++toBeInstalledApp;
                }
            }

        }
        else
        {
            LOGINFO("Preinstall action: FORCE INSTALL of all %zu packages (installed version check skipped)", preinstallPackages.size());
        }

        // Check if all packages were filtered out after forceInstall=false filtering
        if (preinstallPackages.empty())
        {
            LOGINFO("No packages to preinstall after filtering. Sending OnPreinstallationComplete event");
            mAdminLock.Lock();
            mPreinstallState = State::COMPLETED;
            mAdminLock.Unlock();
            releasePackageManagerObject(packageInstaller);
            sendOnPreinstallationCompleteEvent();
            result = Core::ERROR_NONE;
            return result;
        }

        releasePackageManagerObject(packageInstaller);

        mAdminLock.Lock();
        mPreinstallState = State::IN_PROGRESS;
        mAdminLock.Unlock();
        try
        {
            mInstallThread = std::thread(&PreinstallManagerImplementation::installPackages, this, std::move(preinstallPackages));
            result = Core::ERROR_NONE;
        }
        catch (...)
        {
            LOGERR("Failed to start preinstall worker thread");
            mAdminLock.Lock();
            mPreinstallState = State::NOT_STARTED;
            mAdminLock.Unlock();
        }
        return result;
    }

    /*
     * @brief Provides the state of preinstallation process
     * @Params[out] : State& state - Value can be NOT_STARTED/IN_PROGRESS/COMPLETED
     * @return      : Core::hresult
     */
    Core::hresult PreinstallManagerImplementation::GetPreinstallState(State& state)
    {
        LOGINFO("PreinstallState API called");
        mAdminLock.Lock();
        state = mPreinstallState;
        mAdminLock.Unlock();
        return Core::ERROR_NONE;
    }

    } /* namespace Plugin */
} /* namespace WPEFramework */
