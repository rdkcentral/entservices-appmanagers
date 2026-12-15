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

#include <chrono>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#include <cstdio>
#include <sys/stat.h>

#include "DownloadManagerImplementation.h"
#include "DownloadManagerDownloadError.h"
#include "UtilsAppManagerTelemetry.h"

#define DOWNLOADER_DOWNLOAD_ID_START        (2000)

/* Idle re-check interval for the downloader thread's condition-variable wait.
 * This is only a periodic backstop: real wakeups arrive immediately via
 * notify_one (new job queued in Download() or shutdown in Deinitialize()).
 * It is intentionally distinct from the retry-backoff seed (waitTime). */
#define DOWNLOADER_IDLE_WAIT_SECONDS        (60)

namespace WPEFramework {
namespace Plugin {

    static bool prepareManagedDownloadDirectory(std::string& downloadDir, int& directoryFd)
    {
        if (downloadDir.empty() || downloadDir.front() != '/') {
            return false;
        }
        while (downloadDir.size() > 1 && downloadDir.back() == '/') {
            downloadDir.pop_back();
        }
        if (mkdir(downloadDir.c_str(), 0750) != 0 && errno != EEXIST) {
            return false;
        }

        char resolved[PATH_MAX];
        struct stat directoryStat;
        if (realpath(downloadDir.c_str(), resolved) == nullptr
            || lstat(resolved, &directoryStat) != 0
            || !S_ISDIR(directoryStat.st_mode)) {
            return false;
        }
        if (directoryStat.st_uid != geteuid()
            || (directoryStat.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
            return false;
        }

        if (std::string(resolved) == "/") {
            return false;
        }

        const int openedDirectory = open(resolved, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        struct stat openedStat;
        if (openedDirectory < 0
            || fstat(openedDirectory, &openedStat) != 0
            || openedStat.st_dev != directoryStat.st_dev
            || openedStat.st_ino != directoryStat.st_ino) {
            if (openedDirectory >= 0) {
                close(openedDirectory);
            }
            return false;
        }

        downloadDir = resolved;
        directoryFd = openedDirectory;
        return true;
    }

    static bool removeManagedDownload(const std::string& fileLocator, const std::string& downloadDir, int directoryFd)
    {
        if (downloadDir.empty() || downloadDir == "/" || fileLocator.empty() || fileLocator.front() != '/' || directoryFd < 0) {
            return false;
        }

        if (fileLocator.find("/../") != std::string::npos
            || fileLocator.find("/./") != std::string::npos
            || fileLocator.find("//") != std::string::npos) {
            return false;
        }
        const size_t separator = fileLocator.find_last_of('/');
        if (separator == std::string::npos) {
            return false;
        }
        const std::string parent = separator == 0 ? "/" : fileLocator.substr(0, separator);
        char resolvedParent[PATH_MAX];
        if (realpath(parent.c_str(), resolvedParent) == nullptr || downloadDir != resolvedParent) {
            return false;
        }

        const std::string filename = fileLocator.substr(separator + 1);
        if (filename.compare(0, 7, "package") != 0 || filename.size() == 7 || filename.find('/') != std::string::npos) {
            return false;
        }
        for (size_t index = 7; index < filename.size(); ++index) {
            if (filename[index] < '0' || filename[index] > '9') {
                return false;
            }
        }

        struct stat fileStat;
        const bool valid = fstatat(directoryFd, filename.c_str(), &fileStat, AT_SYMLINK_NOFOLLOW) == 0
            && S_ISREG(fileStat.st_mode)
            && fileStat.st_uid == geteuid();
        return valid && unlinkat(directoryFd, filename.c_str(), 0) == 0;
    }

    RDKAM_DEFINE_TELEMETRY_CLIENT(WPEFramework::Plugin::DownloadManagerTelemetryReporting, "downloadManagerBootstrapTime")

    SERVICE_REGISTRATION(DownloadManagerImplementation, 1, 0);

    DownloadManagerImplementation::DownloadManagerImplementation()
        : mDownloadManagerNotification()
        , mDownloaderRunFlag(true)
        , mDownloadId(DOWNLOADER_DOWNLOAD_ID_START)
        , mDownloadPath("")
        , mDownloadDirectoryFd(-1)
        , mCurrentservice(nullptr)
    {
        LOGINFO("DM: ctor DownloadManagerImplementation: %p", this);
        mHttpClient = std::unique_ptr<DownloadManagerHttpClient>(new DownloadManagerHttpClient);
    }

    DownloadManagerImplementation::~DownloadManagerImplementation()
    {
        LOGINFO("DM: dtor DownloadManagerImplementation: %p", this);
        if (mDownloadDirectoryFd >= 0) {
            close(mDownloadDirectoryFd);
            mDownloadDirectoryFd = -1;
        }

        std::list<Exchange::IDownloadManager::INotification*>::iterator itDownloader(mDownloadManagerNotification.begin());
        {
            while (itDownloader != mDownloadManagerNotification.end())
            {
                (*itDownloader)->Release();
                itDownloader++;
            }
        }
        mDownloadManagerNotification.clear();
    }

    // Validate that a file path is within the download directory
    // Prevents arbitrary file deletion via path traversal
    bool DownloadManagerImplementation::isValidDownloadPath(const std::string& fileLocator) const
    {
        if (fileLocator.empty())
        {
            return false;
        }

        // Reject path traversal components
        const bool hasTraversalComponent =
            (fileLocator == "..") ||
            (fileLocator.compare(0, 3, "../") == 0) ||
            (fileLocator.find("/../") != std::string::npos) ||
            (fileLocator.size() >= 3 && fileLocator.compare(fileLocator.size() - 3, 3, "/..") == 0);
        if (hasTraversalComponent)
        {
            LOGWARN("Rejected path with traversal sequence: %s", fileLocator.c_str());
            return false;
        }

        // Canonicalize the download directory once
        char resolvedDownloadDir[PATH_MAX];
        std::string canonicalDownloadDir;
        if (!mDownloadPath.empty())
        {
            if (realpath(mDownloadPath.c_str(), resolvedDownloadDir) == nullptr)
            {
                LOGERR("Failed to canonicalize download directory: %s", mDownloadPath.c_str());
                return false;
            }
            canonicalDownloadDir = resolvedDownloadDir;
        }

        // Canonicalize the target path to resolve symlinks
        char resolvedPath[PATH_MAX];
        if (realpath(fileLocator.c_str(), resolvedPath) == nullptr)
        {
            // Path doesn't exist - this is acceptable for deletion of non-existent files
            // but we should still validate the format against the download directory
            // Check if the path would be within the download directory if it existed
            if (!canonicalDownloadDir.empty())
            {
                // Ensure the path starts with the canonical download directory
                if (fileLocator.compare(0, canonicalDownloadDir.length(), canonicalDownloadDir) != 0)
                {
                    LOGERR("Rejected path outside download directory: %s (expected prefix: %s)",
                           fileLocator.c_str(), canonicalDownloadDir.c_str());
                    return false;
                }
                // Ensure path-component boundary (not just string prefix)
                // e.g., reject /opt/downloads-evil/file when download dir is /opt/downloads
                if (canonicalDownloadDir.length() > 1 &&
                    fileLocator.length() > canonicalDownloadDir.length() &&
                    fileLocator[canonicalDownloadDir.length()] != '/')
                {
                    LOGERR("Rejected path not within download directory: %s", fileLocator.c_str());
                    return false;
                }
            }
            return true;
        }

        // Check if the resolved path is within the download directory
        std::string resolved(resolvedPath);
        if (!canonicalDownloadDir.empty())
        {
            // Ensure the resolved path starts with the canonical download directory
            if (resolved.compare(0, canonicalDownloadDir.length(), canonicalDownloadDir) != 0)
            {
                LOGERR("Rejected path outside download directory: %s (expected prefix: %s)",
                       resolved.c_str(), canonicalDownloadDir.c_str());
                return false;
            }
            // Ensure path-component boundary
            if (resolved.length() > canonicalDownloadDir.length() &&
                resolved[canonicalDownloadDir.length()] != '/')
            {
                LOGERR("Rejected path not within download directory: %s", resolved.c_str());
                return false;
            }
            // Reject deleting the download directory itself
            if (resolved == canonicalDownloadDir)
            {
                LOGERR("Rejected attempt to delete download directory itself: %s", resolved.c_str());
                return false;
            }
        }

        return true;
    }

    Core::hresult DownloadManagerImplementation::Register(Exchange::IDownloadManager::INotification* notification)
    {
        LOGINFO("entry");
        ASSERT(notification != nullptr);

        mAdminLock.Lock();
        ASSERT(std::find(mDownloadManagerNotification.begin(), mDownloadManagerNotification.end(), notification) == mDownloadManagerNotification.end());
        if (std::find(mDownloadManagerNotification.begin(), mDownloadManagerNotification.end(), notification) == mDownloadManagerNotification.end())
        {
            mDownloadManagerNotification.push_back(notification);
            notification->AddRef();
        }

        mAdminLock.Unlock();
        LOGINFO("exit");

        return Core::ERROR_NONE;
    }

    Core::hresult DownloadManagerImplementation::Unregister(Exchange::IDownloadManager::INotification* notification)
    {
        LOGINFO();
        ASSERT(notification != nullptr);
        Core::hresult result = Core::ERROR_NONE;

        /* Remove the notification from the list */
        mAdminLock.Lock();
        auto item = std::find(mDownloadManagerNotification.begin(), mDownloadManagerNotification.end(), notification);
        if (item != mDownloadManagerNotification.end())
        {
            notification->Release();
            mDownloadManagerNotification.erase(item);
        }
        else
        {
            LOGERR("DM: Failed to unregister - notification not found!");
            result = Core::ERROR_GENERAL;
        }
        mAdminLock.Unlock();

        return result;
    }

    Core::hresult DownloadManagerImplementation::Initialize(PluginHost::IShell* service)
    {
        LOGINFO("entry");
        std::lock_guard<std::mutex> lifecycleLock(mLifecycleMutex);
        Core::hresult result = Core::ERROR_NONE;
        bool serviceAcquired = false;

        if (nullptr == service)
        {
            LOGERR("DM: Initialization failed - service is null!");
            result = Core::ERROR_GENERAL;
        }
        else if (nullptr != mCurrentservice)
        {
            LOGERR("DM: Initialization failed - already initialized");
            result = Core::ERROR_GENERAL;
        }
        else
        {
            mCurrentservice = service;
            mCurrentservice->AddRef();
            serviceAcquired = true;

            LOGINFO("DM: ConfigLine=%s", service->ConfigLine().c_str());
            DownloadManagerImplementation::Configuration config;
            config.FromString(service->ConfigLine());
            if (true == config.downloadDir.IsSet())
            {
		std::lock_guard<std::mutex> lock(mQueueMutex);
                mDownloadPath = config.downloadDir;
              
                // Remove trailing slashes (unless path is just "/")
                while (!mDownloadPath.empty() && 1 < mDownloadPath.size() && '/' == mDownloadPath.back()) {
                    mDownloadPath.pop_back();
                }
	    }
            LOGINFO("DM: downloadDir=%s", mDownloadPath.c_str());
            if (true == config.downloadId.IsSet())
            {
                std::lock_guard<std::mutex> lock(mQueueMutex);
                mDownloadId = static_cast<uint32_t>(config.downloadId.Value());
            }

            if (!prepareManagedDownloadDirectory(mDownloadPath, mDownloadDirectoryFd))
            {
                LOGERR("DM: Download path is invalid or insecure");
                result = Core::ERROR_GENERAL;
            }
            else
            {
                LOGINFO("DM: Download path ready at '%s'", mDownloadPath.c_str());
                mDownloaderRunFlag.store(true, std::memory_order_relaxed);
                mDownloadThreadPtr = std::unique_ptr<std::thread>(new std::thread(&DownloadManagerImplementation::downloaderRoutine, this, 1));
            }

            RDKAM_TELEMETRY_INIT(service);
        }

        if (result != Core::ERROR_NONE && serviceAcquired && mCurrentservice != nullptr) {
            if (mDownloadDirectoryFd >= 0) {
                close(mDownloadDirectoryFd);
                mDownloadDirectoryFd = -1;
            }
            mCurrentservice->Release();
            mCurrentservice = nullptr;
            DownloadManagerTelemetryReporting::getInstance().reset();
        }
        LOGINFO("exit");
        return result;
    }

    Core::hresult DownloadManagerImplementation::Deinitialize(PluginHost::IShell* service)
    {
        LOGINFO();
        std::lock_guard<std::mutex> lifecycleLock(mLifecycleMutex);
        Core::hresult result = Core::ERROR_NONE;

        /*  Added lock to avoid race condition with downloader
            Stop the downloader thread */
        {
            std::lock_guard<std::mutex> lock(mQueueMutex);
            mDownloaderRunFlag.store(false, std::memory_order_release);
        }
        mDownloadThreadCV.notify_one();
        if (mDownloadThreadPtr && mDownloadThreadPtr->joinable())
        {
            mDownloadThreadPtr->join();
            mDownloadThreadPtr.reset();
        }
        
        /* Clear download queues */
        {
            std::lock_guard<std::mutex> lock(mQueueMutex);
            /* Clear priority queue */
            while (!mPriorityDownloadQueue.empty())
            {
                mPriorityDownloadQueue.pop();
            }

            /* Clear regular queue */
            while (!mRegularDownloadQueue.empty())
            {
                mRegularDownloadQueue.pop();
            }
        }

        {
            std::lock_guard<std::mutex> lock(mQueueMutex);
            if (mDownloadDirectoryFd >= 0) {
                close(mDownloadDirectoryFd);
                mDownloadDirectoryFd = -1;
            }
        }

        if (mCurrentservice != nullptr)
        {
           mCurrentservice->Release();
           mCurrentservice = nullptr;
	}

        DownloadManagerTelemetryReporting::getInstance().reset();

        return result;
    }

    // IDownloadManager methods
    Core::hresult DownloadManagerImplementation::Download(const string& url,
        const Exchange::IDownloadManager::Options &options,
        string &downloadId)
    {
        const auto requestReceivedAt = std::chrono::steady_clock::now();
        Core::hresult result = Core::ERROR_GENERAL;

        mAdminLock.Lock();
        if (!mCurrentservice->SubSystems()->IsActive(PluginHost::ISubSystem::INTERNET))
        {
            LOGERR("DM: Download failed - no internet! url=%s priority=%d retries=%u rateLimit=%u",
                   url.c_str(), options.priority, options.retries, options.rateLimit);
            result = Core::ERROR_UNAVAILABLE;
            DownloadManagerTelemetryReporting::getInstance().recordDownloadErrorTelemetry("NO_INTERNET", static_cast<int>(DownloadReason::DOWNLOAD_FAILURE));
        }
        else if (url.empty())
        {
            LOGERR("DM: Download failed - empty URL! priority=%d retries=%u rateLimit=%u",
                   options.priority, options.retries, options.rateLimit);
            DownloadManagerTelemetryReporting::getInstance().recordDownloadErrorTelemetry("EMPTY_URL", static_cast<int>(DownloadReason::DOWNLOAD_FAILURE));
        }
        else
        {
            std::lock_guard<std::mutex> lock(mQueueMutex);
            std::string downloadIdStr = std::to_string(++mDownloadId);
            DownloadInfoPtr newDownload = std::make_shared<DownloadInfo>(url, downloadIdStr, options.priority, options.retries, options.rateLimit, requestReceivedAt);
            if (newDownload != nullptr)
            {
                std::string filename = "";
                if ("/" == mDownloadPath) {
                    filename = mDownloadPath + "package" + newDownload->getId();
                } else {
                    filename = mDownloadPath + "/" + "package" + newDownload->getId();
                }

                newDownload->setFileLocator(filename);

                /* Check the priority download request */
                if (options.priority)
                {
                    /* Added to priority queue download */
                    mPriorityDownloadQueue.push(newDownload);
                }
                else
                {
                    /* Added to regular queue download */
                    mRegularDownloadQueue.push(newDownload);
                }
                LOGINFO("DM: Queued download request: id=%s priority=%d priorityDepth=%zu regularDepth=%zu",
                        newDownload->getId().c_str(), newDownload->getPriority(),
                        mPriorityDownloadQueue.size(), mRegularDownloadQueue.size());
                mDownloadThreadCV.notify_one();
                LOGINFO("DM: Download Request: id=%s url=%s priority=%d retries=%u rateLimit=%u",
                        newDownload->getId().c_str(), newDownload->getUrl().c_str(),
                        newDownload->getPriority(), newDownload->getRetries(),
                        newDownload->getRateLimit());

                /* Returning queued download id */
                downloadId = newDownload->getId();
                result = Core::ERROR_NONE;
            }
            else
            {
                LOGERR("DM: Failed to create new download - url=%s priority=%d retries=%u rateLimit=%u",
                       url.c_str(), options.priority, options.retries, options.rateLimit);
            }
        }
        mAdminLock.Unlock();

        return result;
    }

    Core::hresult DownloadManagerImplementation::Pause(const string &downloadId)
    {
        Core::hresult result = Core::ERROR_GENERAL;

        std::lock_guard<std::mutex> lock(mQueueMutex);
        if (!downloadId.empty() && (mCurrentDownload.get() != nullptr) && mHttpClient)
        {
            if (downloadId.compare(mCurrentDownload->getId()) == 0)
            {
                mHttpClient->pause();
                LOGINFO("DM: downloadId %s paused", downloadId.c_str());
                result = Core::ERROR_NONE;
            }
            else
            {
                LOGWARN("DM: Pause failed - ID mismatch! Requested=%s, Active=%s",
                        downloadId.c_str(), mCurrentDownload->getId().c_str());
                result = Core::ERROR_UNKNOWN_KEY;
            }
        }
        else
        {
            LOGERR("DM: Pause failed - downloadId=%s mCurrentDownload=%p mHttpClient=%p",
                   downloadId.c_str(), mCurrentDownload.get(), mHttpClient.get());
        }

        return result;
    }

    Core::hresult DownloadManagerImplementation::Resume(const string &downloadId)
    {
        Core::hresult result = Core::ERROR_GENERAL;

        std::lock_guard<std::mutex> lock(mQueueMutex);
        if (!downloadId.empty() && (mCurrentDownload.get() != nullptr) && mHttpClient)
        {
            if (downloadId.compare(mCurrentDownload->getId()) == 0)
            {
                mHttpClient->resume();
                LOGINFO("DM: downloadId %s resumed", downloadId.c_str());
                result = Core::ERROR_NONE;
            }
            else
            {
                LOGWARN("DM: Resume failed - ID mismatch! Requested=%s, Active=%s",
                        downloadId.c_str(), mCurrentDownload->getId().c_str());
                result = Core::ERROR_UNKNOWN_KEY;
            }
        }
        else
        {
            LOGERR("DM: Resume failed - downloadId=%s mCurrentDownload=%p mHttpClient=%p",
                   downloadId.c_str(), mCurrentDownload.get(), mHttpClient.get());
        }

        return result;
    }

    Core::hresult DownloadManagerImplementation::Cancel(const string &downloadId)
    {
        Core::hresult result = Core::ERROR_GENERAL;

        std::lock_guard<std::mutex> lock(mQueueMutex);
        if (!downloadId.empty() && (mCurrentDownload.get() != nullptr) && mHttpClient)
        {
            if (downloadId.compare(mCurrentDownload->getId()) == 0)
            {
                mCurrentDownload->cancel();
                mHttpClient->cancel();
                LOGINFO("DM: downloadId %s cancelled", downloadId.c_str());
                result = Core::ERROR_NONE;
            }
            else
            {
                LOGWARN("DM: Cancel failed - ID mismatch! Requested=%s, Active=%s",
                        downloadId.c_str(), mCurrentDownload->getId().c_str());
                result = Core::ERROR_UNKNOWN_KEY;
            }
        }
        else
        {
            LOGERR("DM: Cancel failed - downloadId=%s mCurrentDownload=%p mHttpClient=%p",
                   downloadId.c_str(), mCurrentDownload.get(), mHttpClient.get());
        }

        return result;
    }

    /*Core::hresult DownloadManagerImplementation::Delete(const string &fileLocator)
    {
        if (fileLocator.empty())
        {
            LOGWARN("DM: Delete failed - fileLocator is empty!");
            return Core::ERROR_BAD_REQUEST;
        }

        Core::hresult result = Core::ERROR_GENERAL;
        std::lock_guard<std::mutex> lock(mQueueMutex);
        if ((mCurrentDownload.get() != nullptr) &&
            (fileLocator.compare(mCurrentDownload->getFileLocator()) == 0))
        {
            LOGWARN("DM: requested download is in-progress");
            return result;
        }

<<<<<<< HEAD
        if (removeManagedDownload(fileLocator, mDownloadPath, mDownloadDirectoryFd))
=======
        if (fileLocator.find("..") != std::string::npos)
        {
            LOGWARN("DM: Delete failed - traversal sequence in path: %s", fileLocator.c_str());
            return Core::ERROR_BAD_REQUEST;
        }

        int dirFd = open(mDownloadPath.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dirFd < 0)
        {
            LOGERR("DM: Delete failed - cannot open download directory '%s' errno=%d", mDownloadPath.c_str(), errno);
            return result;
        }

        if (!isValidDownloadPath(fileLocator))
        {
            LOGERR("DM: Delete failed - invalid file path: %s", fileLocator.c_str());
            close(dirFd);
            return Core::ERROR_BAD_REQUEST;
        }

        char canonicalDownloadDir[PATH_MAX];
        char fdPath[64];
        int rc = snprintf(fdPath, sizeof(fdPath), "/proc/self/fd/%d", dirFd);
        if ((rc < 0) || (rc >= static_cast<int>(sizeof(fdPath))) ||
            (realpath(fdPath, canonicalDownloadDir) == nullptr))
        {
            LOGERR("DM: Delete failed - cannot resolve opened download directory errno=%d", errno);
            close(dirFd);
            return result;
        }

        char resolvedPath[PATH_MAX];
        std::string pathForValidation = fileLocator;
        if (realpath(fileLocator.c_str(), resolvedPath) != nullptr)
        {
            pathForValidation = resolvedPath;
        }

        const std::string canonicalDir(canonicalDownloadDir);
        const std::string canonicalPrefix = ("/" == canonicalDir) ? canonicalDir : (canonicalDir + "/");
        if (pathForValidation.compare(0, canonicalPrefix.length(), canonicalPrefix) != 0)
        {
            LOGERR("DM: Delete failed - path outside download directory: %s", fileLocator.c_str());
            close(dirFd);
            return Core::ERROR_BAD_REQUEST;
        }

        std::string configuredPrefix = mDownloadPath;
        if ((configuredPrefix != "/") && !configuredPrefix.empty() && configuredPrefix.back() != '/') {
             configuredPrefix += "/";
        }

        const std::string* matchedPrefix = nullptr;
        if (fileLocator.compare(0, configuredPrefix.length(), configuredPrefix) == 0) {
            matchedPrefix = &configuredPrefix;
        }
        else if (fileLocator.compare(0, canonicalPrefix.length(), canonicalPrefix) == 0) {
          matchedPrefix = &canonicalPrefix;
        }
        else{
            LOGERR("DM: Delete failed - path outside download directory: %s", fileLocator.c_str());
            close(dirFd);
            return Core::ERROR_BAD_REQUEST;
        }

        const std::string fileName = fileLocator.substr(matchedPrefix->length());
        if (fileName.empty() || fileName.find('/') != std::string::npos)
        {
            LOGERR("DM: Delete failed - not a direct child of download directory: %s", fileLocator.c_str());
            close(dirFd);
            return Core::ERROR_BAD_REQUEST;
        }

        if (unlinkat(dirFd, fileName.c_str(), 0) == 0)
>>>>>>> origin/topic/RDKEMW-24508
        {
            LOGINFO("DM: managed download deleted");
            result = Core::ERROR_NONE;
        }
        else
        {
<<<<<<< HEAD
LOGWARN("DM: fileLocator rejected or delete failed");
=======
            LOGERR("DM: fileLocator '%s' delete failed errno=%d", fileLocator.c_str(), errno);
>>>>>>> origin/topic/RDKEMW-24508
        }
        close(dirFd);
        return result;
    }*/

    Core::hresult DownloadManagerImplementation::Delete(const string &fileLocator)
{
    if (fileLocator.empty())
    {
        LOGWARN("DM: Delete failed - fileLocator is empty!");
        return Core::ERROR_BAD_REQUEST;
    }

    Core::hresult result = Core::ERROR_GENERAL;
    std::lock_guard<std::mutex> lock(mQueueMutex);
    if ((mCurrentDownload.get() != nullptr) &&
        (fileLocator.compare(mCurrentDownload->getFileLocator()) == 0))
    {
        LOGWARN("DM: requested download is in-progress");
        return result;
    }

    if (fileLocator.find("..") != std::string::npos)
    {
        LOGWARN("DM: Delete failed - traversal sequence in path: %s", fileLocator.c_str());
        return Core::ERROR_BAD_REQUEST;
    }

    if (removeManagedDownload(fileLocator, mDownloadPath, mDownloadDirectoryFd))
    {
        LOGINFO("DM: managed download deleted");
        result = Core::ERROR_NONE;
    }
    else
    {
        LOGWARN("DM: fileLocator rejected or delete failed");
    }

    return result;
}

    Core::hresult DownloadManagerImplementation::Progress(const string &downloadId, uint8_t &percent)
    {
        Core::hresult result = Core::ERROR_GENERAL;

        std::lock_guard<std::mutex> lock(mQueueMutex);
        if (!downloadId.empty() && (mCurrentDownload.get() != nullptr) && mHttpClient)
        {
            if (downloadId.compare(mCurrentDownload->getId()) == 0)
            {
                percent = mHttpClient->getProgress();
                LOGINFO("DM: Download Progress percent %u", percent);
                result = Core::ERROR_NONE;
            }
            else
            {
                result = Core::ERROR_UNKNOWN_KEY;
            }
        }
        else
        {
            LOGERR("DM: Progress failed - downloadId=%s mCurrentDownload=%p mHttpClient=%p",
                   downloadId.c_str(), mCurrentDownload.get(), mHttpClient.get());
        }

        return result;
    }

    Core::hresult DownloadManagerImplementation::RateLimit(const string &downloadId, const uint32_t &limit)
    {
        Core::hresult result = Core::ERROR_GENERAL;

        std::lock_guard<std::mutex> lock(mQueueMutex);
        if (!downloadId.empty() && (mCurrentDownload.get() != nullptr) && mHttpClient)
        {
            if (downloadId.compare(mCurrentDownload->getId()) == 0)
            {
                LOGINFO("DM: downloadId='%s' limit=%u", downloadId.c_str(), limit);
                mCurrentDownload->setRateLimit(limit);
                mHttpClient->setRateLimit(limit);
                result = Core::ERROR_NONE;
            }
            else
            {
                LOGWARN("DM: '%s' download is not active - unable to set rate limit=%u!", downloadId.c_str(), limit);
                result = Core::ERROR_UNKNOWN_KEY;
            }
        }
        else
        {
            LOGERR("DM: Set RateLimit Failed - mCurrentDownload=%p", mCurrentDownload.get());
        }

        return result;
    }

    void DownloadManagerImplementation::downloaderRoutine(int waitTime)
    {
        while (mDownloaderRunFlag.load(std::memory_order_acquire))
        {
            DownloadInfoPtr downloadRequest = nullptr;
            {
                std::unique_lock<std::mutex> lock(mQueueMutex);
                // Use a bounded wait to avoid indefinite blocking and to periodically re-check the run flag / queues
                const bool ready = mDownloadThreadCV.wait_for(lock,std::chrono::seconds(DOWNLOADER_IDLE_WAIT_SECONDS), [&] {
                    return !mDownloaderRunFlag.load(std::memory_order_acquire) || !mPriorityDownloadQueue.empty() || !mRegularDownloadQueue.empty();
                });
                if (!mDownloaderRunFlag.load(std::memory_order_acquire))
                    break;
                if (!ready) {
                    continue;
                }
                downloadRequest = pickDownloadJob();
            } //unlock mutex

            if (!downloadRequest)
            {
                LOGWARN("DM: No download request available - continuing loop!");
                continue;
            }

            DownloadManagerHttpClient::Status status = DownloadManagerHttpClient::Status::Success;
            int attemptCount = 0;

            LOGINFO("DM: Starting downloadId=%s url=%s file=%s retries=%d rateLimit=%u",
                    downloadRequest->getId().c_str(), downloadRequest->getUrl().c_str(),
                    downloadRequest->getFileLocator().c_str(), downloadRequest->getRetries(),
                    downloadRequest->getRateLimit());

            time_t downloadStartTime = DownloadManagerTelemetryReporting::getInstance().getCurrentTimestampMs();
            uint32_t totalRetries = 0;
            auto firstAttemptAt = downloadRequest->getRequestReceivedAt();

            for (int i = 0; i < downloadRequest->getRetries(); ++i)
            {
                attemptCount = i + 1;
                if (i > 0)
                {
                    int retryWaitTime = nextRetryDuration(waitTime);
                    LOGDBG("DM: Retry %d/%d: Waiting %d seconds before retrying...",
                            attemptCount, downloadRequest->getRetries(), retryWaitTime);
                    std::this_thread::sleep_for(std::chrono::seconds(retryWaitTime));

                    if (downloadRequest->cancelled())
                    {
                        LOGINFO("DM: Download cancelled: id=%s !", downloadRequest->getId().c_str());
                        break;
                    }
                    ++totalRetries;
                }
                else
                {
                    firstAttemptAt = std::chrono::steady_clock::now();
                }

                LOGDBG("DM: Attempting download (%d/%d): id=%s url=%s file=%s rateLimit=%u",
                        attemptCount, downloadRequest->getRetries(),
                        downloadRequest->getId().c_str(),
                        downloadRequest->getUrl().c_str(),
                        downloadRequest->getFileLocator().c_str(),
                        downloadRequest->getRateLimit());

                auto begin = std::chrono::steady_clock::now();
                status = mHttpClient->downloadFile(downloadRequest->getUrl(),
                                        downloadRequest->getFileLocator(),
                                        downloadRequest->getRateLimit(),
                                        mDownloadDirectoryFd);
                auto end = std::chrono::steady_clock::now();
                auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(end - begin).count();
                long httpCode = mHttpClient->getStatusCode();
                if ((DownloadManagerHttpClient::Status::DiskError != status) && (httpCode >= 400))
                {
                    status = DownloadManagerHttpClient::Status::HttpError;
                }
                if (status == DownloadManagerHttpClient::Status::Success)
                {
                    LOGINFO("DM: Download succeeded (took %lldms): id=%s url=%s file=%s retries=%d rateLimit=%u http_code=%ld",
                    elapsed, downloadRequest->getId().c_str(), downloadRequest->getUrl().c_str(),
                    downloadRequest->getFileLocator().c_str(), downloadRequest->getRetries(),
                    downloadRequest->getRateLimit(), httpCode);
                    break;
                }

                if (httpCode == 404)
                {
                    LOGERR("DM: Download file not found (404) - id=%s url=%s status=%d",
                            downloadRequest->getId().c_str(), downloadRequest->getUrl().c_str(), status);
                    status = DownloadManagerHttpClient::Status::HttpError;
                    break;
                }

                LOGDBG("DM: Attempt download (%d/%d): status=%d http_code=%ld elapsed=%lld ms",
                        attemptCount, downloadRequest->getRetries(), status, httpCode, elapsed);
            }

            if (status != DownloadManagerHttpClient::Status::Success)
            {
                LOGERR("DM: Download failed %d/%d: id=%s status=%d",
                       attemptCount, downloadRequest->getRetries(), downloadRequest->getId().c_str(), status);
            }

            DownloadReason reason = static_cast<DownloadReason>(DOWNLOAD_REASON_NONE);
            const auto downloadCompletedAt = std::chrono::steady_clock::now();
            int64_t totalDownloadTime = DownloadManagerTelemetryReporting::getInstance().getCurrentTimestampMs() - downloadStartTime;
            bool downloadFailed = false;
            switch (status)
            {
                case DownloadManagerHttpClient::Status::DiskError:
                    reason = DownloadReason::DISK_PERSISTENCE_FAILURE;
                    downloadFailed = true;
                    LOGERR("DM: Download failed due to disk error: id=%s", downloadRequest->getId().c_str());
                    DownloadManagerTelemetryReporting::getInstance().recordDownloadErrorTelemetry(downloadRequest->getId(), static_cast<int>(DownloadReason::DISK_PERSISTENCE_FAILURE));
                    break;

                case DownloadManagerHttpClient::Status::HttpError:
                    reason = DownloadReason::DOWNLOAD_FAILURE;
                    downloadFailed = true;
                    LOGERR("DM: Download failed due to HTTP error: id=%s", downloadRequest->getId().c_str());
                    DownloadManagerTelemetryReporting::getInstance().recordDownloadErrorTelemetry(downloadRequest->getId(), static_cast<int>(DownloadReason::DOWNLOAD_FAILURE));
                    break;

                default:
                    DownloadManagerTelemetryReporting::getInstance().recordDownloadTimeTelemetry(downloadRequest->getId(), totalDownloadTime);
                    break; /* Do nothing */
            }

            bool downloadCompleteTelemetryReady = false;
            uint64_t packageSizeBytes = 0;
            uint64_t timeInQueueMs = 0;
            uint64_t totalTimeMs = 0;
            if (!downloadFailed && !downloadRequest->cancelled())
            {
                struct stat fileStat;
                const std::string locator = downloadRequest->getFileLocator();
                const bool sizeAvailable = (0 == stat(locator.c_str(), &fileStat)) && (fileStat.st_size >= 0);
                const auto packageSize = sizeAvailable ? fileStat.st_size : 0;
                if (!sizeAvailable)
                {
                    LOGERR("DM: AppPackageDownloadComplete telemetry skipped: cannot get package size for id=%s (%s)",
                           downloadRequest->getId().c_str(), strerror(errno));
                }
                else
                {
                    packageSizeBytes = static_cast<uint64_t>(packageSize);
                    timeInQueueMs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                        firstAttemptAt - downloadRequest->getRequestReceivedAt()).count());
                    totalTimeMs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                        downloadCompletedAt - downloadRequest->getRequestReceivedAt()).count());
                    downloadCompleteTelemetryReady = true;
                }
            }

            notifyDownloadStatus(downloadRequest->getId(), downloadRequest->getFileLocator(), reason);
            if (downloadCompleteTelemetryReady)
            {
                DownloadManagerTelemetryReporting::getInstance().publishAppPackageDownloadCompleteTelemetry(
                    downloadRequest->getId(),
                    packageSizeBytes,
                    downloadRequest->getPriority(),
                    static_cast<uint64_t>(downloadRequest->getRateLimit()),
                    totalRetries,
                    timeInQueueMs,
                    totalTimeMs);
            }
            // A user cancellation aborts the transfer and surfaces as HttpError; it is not a download failure.
            if (downloadFailed && !downloadRequest->cancelled())
            {
                DownloadManagerTelemetryReporting::getInstance().publishAppPackageDownloadErrorTelemetry(
                    downloadRequest->getId(),
                    DownloadManagerTelemetry::downloadErrorTelemetry(downloadRequest->getUrl(), status,
                        mHttpClient->getCurlCode(), mHttpClient->getStatusCode()));
            }
            {
                std::lock_guard<std::mutex> lock(mQueueMutex);
                mCurrentDownload.reset();
            }
        }
        LOGINFO("DM: Downloader thread exiting!");
    }

    void DownloadManagerImplementation::notifyDownloadStatus(const string& id, const string& locator, const DownloadReason reason)
    {
        JsonArray list = JsonArray();
        JsonObject obj;
        obj["downloadId"] = id;
        obj["fileLocator"] = locator;
        if (reason != (DownloadReason)DOWNLOAD_REASON_NONE)
        {
            obj["failReason"] = getDownloadReason(reason);
        }
        list.Add(obj);
        std::string jsonstr;
        if (!list.ToString(jsonstr))
        {
            LOGERR("DM: Failed to stringify JsonArray");
        }
        else
        {
            mAdminLock.Lock();
            LOGDBG("DM: OnAppDownloadStatus event: '%s'", jsonstr.c_str());
            for (auto notification: mDownloadManagerNotification)
            {
                notification->OnAppDownloadStatus(jsonstr);
            }
            mAdminLock.Unlock();
        }
    }

    DownloadManagerImplementation::DownloadInfoPtr DownloadManagerImplementation::pickDownloadJob(void)
    {
        if ((!mPriorityDownloadQueue.empty() || !mRegularDownloadQueue.empty()) && mCurrentDownload == nullptr)
        {
            if (!mPriorityDownloadQueue.empty())
            {
                /* Priority queue download request */
                mCurrentDownload = mPriorityDownloadQueue.front();
                mPriorityDownloadQueue.pop();
                LOGINFO("DM: Dequeued priority download request: DownloadId=%s urlBytes=%zu file=%s rateLimit=%u remainingPriority=%zu remainingRegular=%zu",
                    mCurrentDownload->getId().c_str(), mCurrentDownload->getUrl().size(),
                        mCurrentDownload->getFileLocator().c_str(), mCurrentDownload->getRateLimit(),
                        mPriorityDownloadQueue.size(), mRegularDownloadQueue.size());
            }
            else
            {
                /* Regular queue download request */
                if (!mRegularDownloadQueue.empty())
                {
                    mCurrentDownload = mRegularDownloadQueue.front();
                    mRegularDownloadQueue.pop();
                        LOGINFO("DM: Dequeued regular download request: DownloadId=%s urlBytes=%zu file=%s rateLimit=%u remainingPriority=%zu remainingRegular=%zu",
                            mCurrentDownload->getId().c_str(), mCurrentDownload->getUrl().size(),
                            mCurrentDownload->getFileLocator().c_str(), mCurrentDownload->getRateLimit(),
                            mPriorityDownloadQueue.size(), mRegularDownloadQueue.size());
                }
            }
        }
        return mCurrentDownload;
    }

} // namespace Plugin
} // namespace WPEFramework
