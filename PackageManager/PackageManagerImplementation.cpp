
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

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cinttypes> // Required for PRIu64
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <sstream>
#include <sys/statvfs.h>
#include <system_error>
#include <utility>
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

// Spec: entservices-appmanagers
#include "PackageManagerImplementation.h"
#include "PackageManagerTelemetryReporting.h"
#include "RuntimeConfigPayload.h"
#include "UtilsAppManagerTelemetry.h"

/* Until we don't get it from Package configuration, use size as 1MB */
#define STORAGE_MAX_SIZE 1024

#define PACKAGES_STORAGE_PATH "/media/apps/sky/packages"

namespace WPEFramework {
namespace Plugin {

    std::mutex PackageManagerImplementation::mDirSizeLock;
    uint64_t PackageManagerImplementation::mDirSizeBytes = 0;

    int PackageManagerImplementation::getSize(const char*, const struct stat* sb, int typeflag, struct FTW*)
    {
        if ((FTW_NS != typeflag) && (FTW_DNR != typeflag) && (nullptr != sb)) {
            // st_blocks is always in 512-byte units, matching `du -sk`.
            mDirSizeBytes += static_cast<uint64_t>(sb->st_blocks) * 512;
        }
        return 0;
    }

    bool PackageManagerImplementation::getDirectorySizeInBytes(const std::string& path, uint64_t& sizeBytes)
    {
        std::lock_guard<std::mutex> lock(mDirSizeLock);
        mDirSizeBytes = 0;
        if (0 != nftw(path.c_str(), getSize, 64, FTW_PHYS | FTW_MOUNT)) {
            return false;
        }
        sizeBytes = mDirSizeBytes;
        return true;
    }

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

    static bool writeReadyMarker()
    {
        const int marker = open(PACKAGE_MANAGER_MARKER_FILE, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (marker < 0) {
            return false;
        }
        struct stat markerStat;
        const char value[] = "PackageManager initialized successfully\n";
        const bool valid = fstat(marker, &markerStat) == 0
            && S_ISREG(markerStat.st_mode)
            && markerStat.st_uid == geteuid();
        const bool written = valid
            && ftruncate(marker, 0) == 0
            && write(marker, value, sizeof(value) - 1) == static_cast<ssize_t>(sizeof(value) - 1);
        close(marker);
        return written;
    }

    static bool removeReadyMarker()
    {
        struct stat markerStat;
        return lstat(PACKAGE_MANAGER_MARKER_FILE, &markerStat) == 0
            && S_ISREG(markerStat.st_mode)
            && markerStat.st_uid == geteuid()
            && unlink(PACKAGE_MANAGER_MARKER_FILE) == 0;
    }

    RDKAM_DEFINE_TELEMETRY_CLIENT(WPEFramework::Plugin::PackageManagerTelemetryReporting, "packageManagerBootstrapTime")

    SERVICE_REGISTRATION(PackageManagerImplementation, 2, 0);

    #define CHECK_CACHE() { if ((!cacheInitialized) || (packageImpl.get() == nullptr)) { \
        LOGTRACE("Cache is not initialized!"); \
        return Core::ERROR_UNAVAILABLE; \
    }}

    PackageManagerImplementation::PackageManagerImplementation()
        : mDownloaderNotifications()
        , mInstallNotifications()
        , mNextDownloadId(1000)
        , mCurrentservice(nullptr)
        , mStorageManagerObject(nullptr)
    {
        LOGINFO("ctor PackageManagerImplementation: %p", this);
        mHttpClient = std::unique_ptr<HttpClient>(new HttpClient);
    }

    PackageManagerImplementation::~PackageManagerImplementation()
    {
        LOGINFO("dtor PackageManagerImplementation: %p", this);
        if (mDownloadDirectoryFd >= 0) {
            close(mDownloadDirectoryFd);
            mDownloadDirectoryFd = -1;
        }

        std::list<Exchange::IPackageInstaller::INotification*>::iterator index(mInstallNotifications.begin());
        {
            while (index != mInstallNotifications.end()) {
                (*index)->Release();
                index++;
            }
        }
        mInstallNotifications.clear();

        if (mStorageManagerObject != nullptr) {
            releaseStorageManagerObject();
        }

        std::list<Exchange::IPackageDownloader::INotification*>::iterator itDownloader(mDownloaderNotifications.begin());
        {
            while (itDownloader != mDownloaderNotifications.end()) {
                (*itDownloader)->Release();
                itDownloader++;
            }
        }
        mDownloaderNotifications.clear();
    }

    Core::hresult PackageManagerImplementation::Register(Exchange::IPackageDownloader::INotification* notification)
    {
        LOGINFO();
        ASSERT(notification != nullptr);

        mAdminLock.Lock();
        ASSERT(std::find(mDownloaderNotifications.begin(), mDownloaderNotifications.end(), notification) == mDownloaderNotifications.end());
        if (std::find(mDownloaderNotifications.begin(), mDownloaderNotifications.end(), notification) == mDownloaderNotifications.end()) {
            mDownloaderNotifications.push_back(notification);
            notification->AddRef();
        }

        mAdminLock.Unlock();

        return Core::ERROR_NONE;
    }

    Core::hresult PackageManagerImplementation::Unregister(Exchange::IPackageDownloader::INotification* notification)
    {
        LOGINFO();
        ASSERT(notification != nullptr);
        Core::hresult result = Core::ERROR_NONE;

        mAdminLock.Lock();
        auto item = std::find(mDownloaderNotifications.begin(), mDownloaderNotifications.end(), notification);
        if (item != mDownloaderNotifications.end()) {
            notification->Release();
            mDownloaderNotifications.erase(item);
        } else {
            result = Core::ERROR_GENERAL;
        }
        mAdminLock.Unlock();

        return result;
    }

    Core::hresult PackageManagerImplementation::Initialize(PluginHost::IShell* service)
    {
        LOGINFO("entry");
        std::lock_guard<std::mutex> lifecycleLock(mLifecycleMutex);
        Core::hresult result = Core::ERROR_GENERAL;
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
            if (Core::ERROR_NONE != createStorageManagerObject()) {
                LOGERR("Failed to create createStorageManagerObject");
            } else {
                LOGINFO("created createStorageManagerObject");
                result = Core::ERROR_NONE;
            }

            RDKAM_TELEMETRY_INIT(mCurrentservice);

            configStr = service->ConfigLine().c_str();
            LOGINFO("ConfigLine=%s", service->ConfigLine().c_str());
            PackageManagerImplementation::Configuration config;
            config.FromString(service->ConfigLine());
            downloadDir = config.downloadDir;
            enablePackageSpecifierRuntimes = config.enablePackageSpecifierRuntimes.Value();

            // Remove trailing slashes (unless path is just "/")
            while (!downloadDir.empty() && 1 < downloadDir.size() && '/' == downloadDir.back()) {
                downloadDir.pop_back();
            }

            LOGINFO("downloadDir=%s", downloadDir.c_str());

            // Validate and canonicalize the configured directory before starting the downloader
            if (result != Core::ERROR_NONE || !prepareManagedDownloadDirectory(downloadDir, mDownloadDirectoryFd)) {
                LOGERR("Download directory is invalid or insecure");
                result = Core::ERROR_GENERAL;
            } else {
                LOGDBG("Download directory ready at '%s'", downloadDir.c_str());
                done = false;
#ifndef DEFER_CACHE_INIT
                // Original behavior: Start cache initialization immediately during Initialize
                mDownloadThreadPtr = std::unique_ptr<std::thread>(new std::thread(&PackageManagerImplementation::downloader, this, 1));
#endif
            }
        }

        if (result != Core::ERROR_NONE && serviceAcquired && mCurrentservice != nullptr) {
            if (mDownloadDirectoryFd >= 0) {
                close(mDownloadDirectoryFd);
                mDownloadDirectoryFd = -1;
            }
            if (mStorageManagerObject != nullptr) {
                releaseStorageManagerObject();
            }
            mCurrentservice->Release();
            mCurrentservice = nullptr;
            PackageManagerTelemetryReporting::getInstance().reset();
        }
        LOGINFO("exit");
        return result;
    }

    Core::hresult PackageManagerImplementation::StartCacheInitialization()
    {
        LOGINFO("entry");
	std::lock_guard<std::mutex> lifecycleLock(mLifecycleMutex);
        Core::hresult result = Core::ERROR_GENERAL;

        if (nullptr == mCurrentservice) {
            LOGERR("mCurrentservice is not initialized; call Initialize() first");
            return result;
        }

#ifdef DEFER_CACHE_INIT
        // Start the downloader thread which will trigger InitializeState()
        if (nullptr == mDownloadThreadPtr.get()) {
            mDownloadThreadPtr = std::unique_ptr<std::thread>(new std::thread(&PackageManagerImplementation::downloader, this, 1));
            LOGINFO("Cache initialization started (downloader thread created)");
            result = Core::ERROR_NONE;
        } else {
            LOGWARN("Downloader thread already running; ignoring duplicate StartCacheInitialization() call");
            result = Core::ERROR_NONE;
        }
#else
        // When DEFER_CACHE_INIT is not defined, thread is already created in Initialize()
        LOGWARN("StartCacheInitialization() called but DEFER_CACHE_INIT not enabled; cache already initialized");
        result = Core::ERROR_NONE;
#endif

        LOGINFO("exit");
        return result;
    }

    Core::hresult PackageManagerImplementation::Deinitialize(PluginHost::IShell* service)
    {
        LOGINFO();
        std::lock_guard<std::mutex> lifecycleLock(mLifecycleMutex);
        Core::hresult result = Core::ERROR_NONE;

        done = true;
        cv.notify_one();
#ifdef DEFER_CACHE_INIT
        // Deferred initialization: thread only exists if StartCacheInitialization() was called
        if (mDownloadThreadPtr) {
            mDownloadThreadPtr->join();
        }
#else
        // Original behavior: thread is created during successful Initialize()
        if (mDownloadThreadPtr && mDownloadThreadPtr->joinable()) {
            mDownloadThreadPtr->join();
        }
#endif
        mDownloadThreadPtr.reset();

        PackageManagerTelemetryReporting::getInstance().reset();
        {
            std::lock_guard<std::mutex> lock(mMutex);
            if (mDownloadDirectoryFd >= 0) {
                close(mDownloadDirectoryFd);
                mDownloadDirectoryFd = -1;
            }
        }
        if (removeReadyMarker()) {
            LOGINFO("Deleted PackageManager marker file");
        } else {
            LOGWARN("Failed to delete PackageManager marker file (errno=%d)", errno);
        }

        if (nullptr != mCurrentservice) {
            mCurrentservice->Release();
            mCurrentservice = nullptr;
        }

        return result;
    }

    Core::hresult PackageManagerImplementation::createStorageManagerObject()
    {
        Core::hresult status = Core::ERROR_GENERAL;

        if (nullptr == mCurrentservice) {
            LOGERR("mCurrentservice is null \n");
        } else if (nullptr == (mStorageManagerObject = mCurrentservice->QueryInterfaceByCallsign<WPEFramework::Exchange::IAppStorageManager>("org.rdk.AppStorageManager"))) {
            LOGERR("mStorageManagerObject is null \n");
        } else {
            LOGINFO("created StorageManager Object\n");
            status = Core::ERROR_NONE;
        }
        return status;
    }

    void PackageManagerImplementation::releaseStorageManagerObject()
    {
        ASSERT(nullptr != mStorageManagerObject);
        if(mStorageManagerObject) {
            mStorageManagerObject->Release();
            mStorageManagerObject = nullptr;
        }
    }

    time_t PackageManagerImplementation::getCurrentTimestamp()
    {
        return PackageManagerTelemetryReporting::getInstance().getCurrentTimestampMs();
    }

    void PackageManagerImplementation::recordAndPublishTelemetryData(const std::string& marker, const std::string& appId,
                                                                     time_t requestTime,
                                                                     const std::string& runtimeId, const std::string& runtimeVersion,
                                                                     int count, const std::string& backend)
    {
        PackageManagerTelemetryReporting::getInstance().recordAndPublishTelemetryData(
            marker,
            appId,
            requestTime,
            runtimeId,
            runtimeVersion,
            count,
            backend);
    }

    // IPackageDownloader methods
    Core::hresult PackageManagerImplementation::Download(const string& url,
        const Exchange::IPackageDownloader::Options &options,
        Exchange::IPackageDownloader::DownloadId &downloadId)
    {
        Core::hresult result = Core::ERROR_NONE;

        if (!mCurrentservice->SubSystems()->IsActive(PluginHost::ISubSystem::INTERNET)) {
            return Core::ERROR_UNAVAILABLE;
        }

        std::lock_guard<std::mutex> lock(mMutex);

        DownloadInfoPtr di = DownloadInfoPtr(new DownloadInfo(url, std::to_string(++mNextDownloadId), options.retries, options.rateLimit));
        std::string filename = "";
        if ("/" == downloadDir) {
            filename = downloadDir + "package" + di->GetId();
        } else {
            filename = downloadDir + "/" + "package" + di->GetId();
        }
        
        di->SetFileLocator(filename);
        if (options.priority) {
            mDownloadQueue.push_front(di);
        } else {
            mDownloadQueue.push_back(di);
        }
        LOGINFO("PM: Queued download request: id=%s priority=%d queueDepth=%zu urlBytes=%zu",
            di->GetId().c_str(), options.priority, mDownloadQueue.size(), url.size());
        cv.notify_one();

        downloadId.downloadId = di->GetId();

        return result;
    }

    Core::hresult PackageManagerImplementation::Pause(const string &downloadId)
    {
        Core::hresult result = Core::ERROR_NONE;

        LOGDBG("Pausing '%s'", downloadId.c_str());
        if (mInprogressDownload.get() != nullptr) {
            if (downloadId.compare(mInprogressDownload->GetId()) == 0) {
                mHttpClient->pause();
                LOGDBG("%s paused", downloadId.c_str());
            } else {
                result = Core::ERROR_UNKNOWN_KEY;
            }
        } else {
            LOGERR("Pause Failed, mInprogressDownload=%p", mInprogressDownload.get());
            result = Core::ERROR_GENERAL;
        }

        return result;
    }

    Core::hresult PackageManagerImplementation::Resume(const string &downloadId)
    {
        Core::hresult result = Core::ERROR_NONE;

        LOGDBG("Resuming '%s'", downloadId.c_str());
        if (mInprogressDownload.get() != nullptr) {
            if (downloadId.compare(mInprogressDownload->GetId()) == 0) {
                mHttpClient->resume();
                LOGDBG("%s resumed", downloadId.c_str());
            } else {
                result = Core::ERROR_UNKNOWN_KEY;
            }
        } else {
            LOGERR("Resume Failed, mInprogressDownload=%p", mInprogressDownload.get());
            result = Core::ERROR_GENERAL;
        }

        return result;
    }

    Core::hresult PackageManagerImplementation::Cancel(const string &downloadId)
    {
        Core::hresult result = Core::ERROR_NONE;

        LOGDBG("Cancelling '%s'", downloadId.c_str());
        if (mInprogressDownload.get() != nullptr) {
            if (downloadId.compare(mInprogressDownload->GetId()) == 0) {
                mInprogressDownload->Cancel();
                mHttpClient->cancel();
                LOGDBG("%s cancelled", downloadId.c_str());
            } else {
                result = Core::ERROR_UNKNOWN_KEY;
            }
        } else {
            LOGERR("Cancel Failed, mInprogressDownload=%p", mInprogressDownload.get());
            result = Core::ERROR_GENERAL;
        }

        return result;
    }

    Core::hresult PackageManagerImplementation::Delete(const string &fileLocator)
    {
        Core::hresult result = Core::ERROR_NONE;
        std::lock_guard<std::mutex> lock(mMutex);

        if ((mInprogressDownload.get() != nullptr) && (fileLocator.compare(mInprogressDownload->GetFileLocator()) == 0)) {
            LOGWARN("%s in in progress", fileLocator.c_str());
            result = Core::ERROR_GENERAL;
        } else {
            if (removeManagedDownload(fileLocator, downloadDir, mDownloadDirectoryFd)) {
                LOGDBG("Managed download deleted");
            } else {
LOGWARN("fileLocator rejected or delete failed");
                result = Core::ERROR_GENERAL;
            }
        }

        return result;
    }

    Core::hresult PackageManagerImplementation::Progress(const string &downloadId, ProgressInfo &progress)
    {
        Core::hresult result = Core::ERROR_NONE;
        LOGDBG("'%s'", downloadId.c_str());
        if (mInprogressDownload.get() != nullptr) {
            progress.progress = mHttpClient->getProgress();
        } else {
            result = Core::ERROR_GENERAL;
        }

        return result;
    }

    Core::hresult PackageManagerImplementation::GetStorageInformation(uint32_t &quotaKB, uint32_t &usedKB)
    {
        Core::hresult result = Core::ERROR_GENERAL;
        struct statvfs fsStat;
        uint64_t usedBytes = 0;

        quotaKB = 0;
        usedKB = 0;

        const string storagePath = PACKAGES_STORAGE_PATH;

        memset(&fsStat, 0, sizeof(fsStat));
        if (0 != statvfs(storagePath.c_str(), &fsStat)) {
            LOGERR("statvfs failed for '%s' errno=%d reason=%s", storagePath.c_str(), errno, strerror(errno));
        } else if (!getDirectorySizeInBytes(storagePath, usedBytes)) {
            LOGERR("Failed to get size of '%s' errno=%d reason=%s", storagePath.c_str(), errno, strerror(errno));
        } else {
            /* f_frsize is the unit of f_bavail, fall back to f_bsize when the filesystem does not report it */
            const uint64_t blockSize = (0 != fsStat.f_frsize) ? static_cast<uint64_t>(fsStat.f_frsize) : static_cast<uint64_t>(fsStat.f_bsize);
            const uint64_t usedKBytes = usedBytes / 1024;
            const uint64_t availableKB = (static_cast<uint64_t>(fsStat.f_bavail) * blockSize) / 1024;

            /* quota = what the directory holds now plus how much more the partition lets it grow */
            usedKB = static_cast<uint32_t>(std::min<uint64_t>(usedKBytes, UINT32_MAX));
            quotaKB = static_cast<uint32_t>(std::min<uint64_t>(usedKBytes + availableKB, UINT32_MAX));

            LOGDBG("path='%s' quotaKB=%u usedKB=%u", storagePath.c_str(), quotaKB, usedKB);
            result = Core::ERROR_NONE;
        }

        return result;
    }

    Core::hresult PackageManagerImplementation::RateLimit(const string &downloadId, const uint64_t &limit)
    {
        Core::hresult result = Core::ERROR_NONE;
        LOGDBG("'%s' limit=%" PRIu64, downloadId.c_str(), limit);
        if (mInprogressDownload.get() != nullptr) {
            if (downloadId.compare(mInprogressDownload->GetId()) == 0) {
                mHttpClient->setRateLimit(limit);
            } else {
                result = Core::ERROR_UNKNOWN_KEY;
            }
        } else {
            LOGERR("set RateLimit Failed, mInprogressDownload=%p", mInprogressDownload.get());
            result = Core::ERROR_GENERAL;
        }
        return result;
    }


    // IPackageInstaller methods
    Core::hresult PackageManagerImplementation::Install(const string &packageId,
        IPackageInstaller::IKeyValueIterator* const& additionalMetadata,
        const string &fileLocator, Exchange::IPackageInstaller::FailReason &failReason)
    {
        Core::hresult result = Core::ERROR_GENERAL;
        /* Get current timestamp at the start of Install for telemetry */
        time_t requestTime = getCurrentTimestamp();

        CHECK_CACHE()
        if (fileLocator.empty()) {
            PackageManagerTelemetryReporting::getInstance().publishAppPackageInstallErrorTelemetry(
                packageId, string(), "SIGNATURE_INVALID");
            LOGERR("fileLocator is empty '%s'", packageId.c_str());
            return Core::ERROR_INVALID_SIGNATURE;
        }
        std::error_code packageSizeError;
        const std::uintmax_t packageSizeBytes = std::filesystem::file_size(fileLocator, packageSizeError);
        const bool packageSizeAvailable = !packageSizeError &&
            (packageSizeBytes <= std::numeric_limits<uint64_t>::max());
        const uint64_t packageSize = packageSizeAvailable
            ? static_cast<uint64_t>(packageSizeBytes)
            : 0;
        LOGDBG("Installing '%s' fileLocator: '%s'", packageId.c_str(), fileLocator.c_str());

        packagemanager::NameValues keyValues;
        if (additionalMetadata != nullptr) {
            struct IPackageInstaller::KeyValue kv;
            while (additionalMetadata->Next(kv) == true) {
                LOGDBG("name: %s val: %s", kv.name.c_str(), kv.value.c_str());
                keyValues.push_back(std::make_pair(kv.name, kv.value));
            }
        }

        std::lock_guard<std::recursive_mutex> lock(mtxState);
        string attemptedPackageId = packageId;
        string version;
        packagemanager::ConfigMetaData fileMetadata;
        const packagemanager::Result metadataResult =
            packageImpl->GetFileMetadata(fileLocator, attemptedPackageId, version, fileMetadata);
        if ((metadataResult != packagemanager::SUCCESS) ||
            attemptedPackageId != packageId || version.empty()) {
            LOGERR("Failed to get valid artifact metadata for packageId: %s", packageId.c_str());
            const bool idMismatch = (metadataResult == packagemanager::SUCCESS) && !version.empty() && (attemptedPackageId != packageId);
            failReason = idMismatch ? FailReason::PACKAGE_MISMATCH_FAILURE : FailReason::INVALID_METADATA_FAILURE;
            PackageManagerTelemetryReporting::getInstance().publishAppPackageInstallErrorTelemetry(
                packageId, version, idMismatch ? "VERSION_MISMATCH" : "METADATA_INVALID");
            State failure;
            failure.installState = InstallState::INSTALL_FAILURE;
            failure.failReason = failReason;
            NotifyInstallStatus(packageId, string(), failure);
            return Core::ERROR_GENERAL;
        }

        bool bNewEntry = false;
        StateKey key { packageId, version };
        auto it = mState.find( key );
        State tempState;
        bool found = it != mState.end();
        State &state = found ? it->second : tempState;
        state.installState = InstallState::INSTALLING;

        NotifyInstallStatus(packageId, version, state);
        string installedVersion = GetInstalledVersion(packageId);
        StateKey installedKey { "", "" };
        if (installedVersion.empty()) {
            // No other versions
            bNewEntry = true;
        } else {
            if (installedVersion.compare(version) == 0) {
                LOGINFO("Same version already installed, upgrading");
            } else {
                // different version
                installedKey  = { packageId, installedVersion };
                auto it = mState.find( installedKey );
                bNewEntry = true;
                if (it != mState.end()) {
                    State &installedState = it->second;
                    if ( installedState.mLockCount ) {
                        LOGINFO("App is locked id: '%s' ver: '%s' count:%d, proceeding with install",
                            packageId.c_str(), installedVersion.c_str(), installedState.mLockCount);
                    }
                }
            }
        }

        if (state.installState == InstallState::INSTALLING) {
            result = Install(packageId, version, keyValues, fileLocator, state);
            if ((result == Core::ERROR_NONE) && (!installedVersion.empty())) {
                setState(packageId, installedVersion, InstallState::UNINSTALLED);
            }

             if (result != Core::ERROR_NONE) {
                string errorTelemetry;
                switch (state.failReason) {
                    case FailReason::PACKAGE_MISMATCH_FAILURE:
                        errorTelemetry = "VERSION_MISMATCH";
                        break;
                    case FailReason::INVALID_METADATA_FAILURE:
                        errorTelemetry = "METADATA_INVALID";
                        break;
                    case FailReason::PERSISTENCE_FAILURE:
                        errorTelemetry = "STORAGE_WRITE_ERROR";
                        break;
                    case FailReason::SIGNATURE_VERIFICATION_FAILURE:
                        errorTelemetry = "SIGNATURE_INVALID";
                        break;
                    case FailReason::GENERAL_FAILURE:
                    case FailReason::NONE:
                    default:
                        LOGWARN("AppPackageInstallError not published for unclassified install failure (reason=%d)",
                            static_cast<int>(state.failReason));
                        break;
                }

                if (!errorTelemetry.empty()) {
                    PackageManagerTelemetryReporting::getInstance().publishAppPackageInstallErrorTelemetry(
                        packageId, version, errorTelemetry);
                }
            }
            if (Core::ERROR_NONE == result) {
                recordAndPublishTelemetryData(TELEMETRY_MARKER_INSTALL_TIME, packageId, requestTime);
            }
        }

        if (bNewEntry) {
            LOGDBG("Inserting id: %s ver: %s ", key.first.c_str(), key.second.c_str());
            mState.insert( { key, state } );
        }

        if (Core::ERROR_NONE == result) {
            if (packageSizeAvailable) {
                const time_t completionTime = getCurrentTimestamp();
                if (completionTime >= requestTime) {
                    PackageManagerTelemetryReporting::getInstance().publishAppPackageInstallCompleteTelemetry(
                        packageId,
                        version,
                        packageSize,
                        static_cast<uint64_t>(completionTime - requestTime));
                } else {
                    LOGWARN("AppPackageInstallComplete telemetry skipped for packageId=%s: invalid install duration",
                        packageId.c_str());
                }
            } else {
                const std::string sizeError = packageSizeError
                    ? packageSizeError.message()
                    : "package size exceeds telemetry range";
                LOGWARN("AppPackageInstallComplete telemetry skipped for packageId=%s: %s",
                    packageId.c_str(), sizeError.c_str());
            }
        }

        return result;
    }

    Core::hresult PackageManagerImplementation::Uninstall(const string &packageId, string &errorReason )
    {
        Core::hresult result = Core::ERROR_GENERAL;

        string errorTelemetry;
        /* Get current timestamp at the start of Uninstall for telemetry */
        time_t requestTime = getCurrentTimestamp();

        LOGDBG("Uninstalling id: '%s'", packageId.c_str());
        CHECK_CACHE()

        std::lock_guard<std::recursive_mutex> lock(mtxState);
        string version;
        auto it = mState.find({packageId, GetInstalledVersion(packageId)});
        if (it != mState.end()) {
            auto &state = it->second;
            version = it->first.second;
            if (state.mLockCount == 0) {
                if (nullptr == mStorageManagerObject) {
                    LOGINFO("Create StorageManager object");
                    if (Core::ERROR_NONE != createStorageManagerObject()) {
                        LOGERR("Failed to create StorageManager");
                    }
                }
                if (nullptr != mStorageManagerObject) {
                    // Step 1: Notify that uninstall is in progress
                    state.installState = InstallState::UNINSTALLING;
                    NotifyInstallStatus(packageId, version, state);

                    // Step 2: Uninstall the package first (symmetric with Install flow)
                    packagemanager::Result pmResult = packageImpl->Uninstall(packageId);
                    if (pmResult == packagemanager::SUCCESS) {
                        LOGINFO("Package uninstallation successful, now deleting storage");
                        
                        // Step 2: Delete storage only after successful uninstallation
                        if(mStorageManagerObject->DeleteStorage(packageId, errorReason) == Core::ERROR_NONE) {
                            LOGINFO("DeleteStorage successful");
                            result = Core::ERROR_NONE;
                            state.installState = InstallState::UNINSTALLED;
                            NotifyInstallStatus(packageId, version, state);
                        } else {
                            LOGERR("DeleteStorage failed after successful Uninstall, errorReason [%s]", errorReason.c_str());
                            LOGWARN("Package binaries removed but storage remains at /opt/persistent/storageManager/%s", packageId.c_str());
                            errorTelemetry = "UNINSTALL_STORAGE_CLEANUP_FAILED";

                            // Design decision: Return ERROR_NONE because primary operation (package removal) succeeded.
                            // Storage cleanup is advisory; state accurately reflects UNINSTALLED.
                            // Persistence failure is captured via telemetry for monitoring.
                            // Returning error would mislead clients (package is gone, retry would fail).
                            result = Core::ERROR_NONE;
                            state.installState = InstallState::UNINSTALLED;
                            NotifyInstallStatus(packageId, version, state);
                        }
                    } else {
                        // Package uninstallation failed, storage remains intact
                        LOGERR("Uninstall failed with result: %d", pmResult);
                        result = Core::ERROR_GENERAL;
                        state.installState = InstallState::UNINSTALL_FAILURE;
                        
                        // Map uninstall failure to fail reason for client notification
                        switch (pmResult) {
                            case packagemanager::Result::VERSION_MISMATCH:
                                errorTelemetry = "UNINSTALL_VERSION_MISMATCH";
                                state.failReason = FailReason::PACKAGE_MISMATCH_FAILURE;
                                break;
                            case packagemanager::Result::PERSISTENCE_FAILURE:
                                errorTelemetry = "UNINSTALL_STORAGE_CLEANUP_FAILED";
                                state.failReason = FailReason::PERSISTENCE_FAILURE;
                                break;
                            case packagemanager::Result::VERIFICATION_FAILURE:
                                errorTelemetry = "UNINSTALL_SIGNATURE_INVALID";
                                state.failReason = FailReason::SIGNATURE_VERIFICATION_FAILURE;
                                break;
                            case packagemanager::Result::FAILED:
                            default:
                                errorTelemetry = "UNINSTALL_FAILED";
                                state.failReason = FailReason::GENERAL_FAILURE;
                                break;
                        }
                        
                        // Notify clients of uninstall failure
                        NotifyInstallStatus(packageId, version, state);
                    }
                } else {
                    result = Core::ERROR_GENERAL;
                    errorTelemetry = "UNINSTALL_FAILED";
                }
            } else {
                state.installState = InstallState::UNINSTALLING;
                NotifyInstallStatus(packageId, version, state);

                LOGWARN("App is locked, uninstall delayed id: '%s' ver: '%s' count:%d", packageId.c_str(), version.c_str(), state.mLockCount);
                state.installState = InstallState::UNINSTALL_BLOCKED;
                NotifyInstallStatus(packageId, version, state);
            } // mLockCount == 0
        } else {
            LOGERR("Package: %s Not found", packageId.c_str());

            result = Core::ERROR_INVALID_PARAMETER;

            errorTelemetry = "UNINSTALL_VERSION_NOT_FOUND";
        }

        if (!errorTelemetry.empty()) {
            PackageManagerTelemetryReporting::getInstance().publishAppPackageInstallErrorTelemetry(
                packageId, version, errorTelemetry);
        } else {
            recordAndPublishTelemetryData(TELEMETRY_MARKER_UNINSTALL_TIME, packageId, requestTime);
        }
        return result;
    }

    Core::hresult PackageManagerImplementation::ListPackages(Exchange::IPackageInstaller::IPackageIterator*& packages)
    {
        CHECK_CACHE()
        LOGTRACE("entry");
        Core::hresult result = Core::ERROR_NONE;
        std::list<Exchange::IPackageInstaller::Package> packageList;
        std::lock_guard<std::recursive_mutex> lock(mtxState);

        for (auto const& [key, state] : mState) {
            Exchange::IPackageInstaller::Package package;
            package.packageId = key.first.c_str();
            package.version = key.second.c_str();
            package.digest = state.digest.c_str();
            package.state = state.installState;
            package.sizeKb = 0;
            getRuntimeConfigUnsigned(state.runtimeConfigPayload, "dataImageSize", package.sizeKb);
            package.packageType = state.packageType.c_str();
            packageList.emplace_back(package);
        }

        packages = (Core::Service<RPC::IteratorType<Exchange::IPackageInstaller::IPackageIterator>>::Create<Exchange::IPackageInstaller::IPackageIterator>(packageList));

        LOGTRACE("exit");

        return result;
    }

    Core::hresult PackageManagerImplementation::Config(const string &packageId, string& runtimeConfigPayload)
    {
        CHECK_CACHE()
        LOGDBG("id: '%s'", packageId.c_str());
        Core::hresult result = Core::ERROR_GENERAL;
        std::lock_guard<std::recursive_mutex> lock(mtxState);

        StateMap::iterator it = mState.find({packageId, GetInstalledVersion(packageId)});
        if (it != mState.end()) {
            auto &state = it->second;
            if (state.installState == InstallState::INSTALLED) {
                runtimeConfigPayload = state.runtimeConfigPayload;
                result = Core::ERROR_NONE;
            }
        } else {
            const auto known = mState.lower_bound({packageId, string()});
            if (known == mState.end() || known->first.first != packageId) {
                LOGERR("Package: %s Not found", packageId.c_str());
                result = Core::ERROR_INVALID_PARAMETER;
            }
        }

        return result;
    }

    Core::hresult PackageManagerImplementation::PackageState(const string &packageId,
        Exchange::IPackageInstaller::InstallState &installState)
    {
        CHECK_CACHE()
        LOGDBG("id: '%s'", packageId.c_str());
        Core::hresult result = Core::ERROR_NONE;
        std::lock_guard<std::recursive_mutex> lock(mtxState);

        auto it = mState.find({packageId, GetInstalledVersion(packageId)});
        const auto last = mLastInstallState.find(packageId);
        if (it != mState.end()) {
            installState = it->second.installState;
            LOGDBG("id: '%s' state: %s", packageId.c_str(), getInstallState(installState).c_str());
        } else if (last != mLastInstallState.end()) {
            installState = last->second;
            LOGDBG("id: '%s' last state: %s", packageId.c_str(), getInstallState(installState).c_str());
        } else {
            LOGERR("Package: %s Not found", packageId.c_str());
            result = Core::ERROR_INVALID_PARAMETER;
        }

        return result;
    }

    Core::hresult PackageManagerImplementation::Register(Exchange::IPackageInstaller::INotification *notification)
    {
        Core::hresult result = Core::ERROR_NONE;

        LOGINFO();
        ASSERT(notification != nullptr);
        mAdminLock.Lock();
        ASSERT(std::find(mInstallNotifications.begin(), mInstallNotifications.end(), notification) == mInstallNotifications.end());
        if (std::find(mInstallNotifications.begin(), mInstallNotifications.end(), notification) == mInstallNotifications.end()) {
            mInstallNotifications.push_back(notification);
            notification->AddRef();
        }
        mAdminLock.Unlock();

        return result;
    }

    Core::hresult PackageManagerImplementation::Unregister(Exchange::IPackageInstaller::INotification *notification) {
        Core::hresult result = Core::ERROR_NONE;

        LOGINFO();
        mAdminLock.Lock();
        auto item = std::find(mInstallNotifications.begin(), mInstallNotifications.end(), notification);
        if (item != mInstallNotifications.end()) {
            notification->Release();
            mInstallNotifications.erase(item);
        }
        else {
            result = Core::ERROR_GENERAL;
        }
        mAdminLock.Unlock();

        return result;
    }

    // IPackageHandler methods
    Core::hresult PackageManagerImplementation::Lock(
        const string &packageId, const Exchange::IPackageHandler::LockReason &lockReason,
        uint32_t &lockId, string &unpackedPath, string& runtimeConfigPayload, Exchange::IPackageHandler::ILockIterator*& appMetadata
        )
    {
        Core::hresult result = Core::ERROR_NONE;
        /* Get current timestamp at the start of Lock for telemetry */
        time_t requestTime = getCurrentTimestamp();

        LOGDBG("id: %s reason=%u", packageId.c_str(), (uint8_t) lockReason);
        CHECK_CACHE()

        std::lock_guard<std::recursive_mutex> lock(mtxState);
#ifdef USE_LIBPACKAGE_RALF
        if (mPendingRuntimeUnlocks.find(packageId) != mPendingRuntimeUnlocks.end()) {
            LOGWARN("Cannot lock package %s while runtime unlock cleanup is pending", packageId.c_str());
            return Core::ERROR_INPROGRESS;
        }
#endif
        packagemanager::ConfigMetaData config;      // XXX: cleanup
        packagemanager::NameValues locks;
        const string installedVersion = GetInstalledVersion(packageId);
        for (auto it = mState.lower_bound({packageId, string()});
             it != mState.end() && it->first.first == packageId; ++it) {
            if (it->second.mLockCount > 0 && it->first.second != installedVersion) {
                LOGWARN("Cannot lock package %s:%s while version %s is still locked",
                    packageId.c_str(), installedVersion.c_str(), it->first.second.c_str());
                return Core::ERROR_INPROGRESS;
            }
        }
        result = LockPackage(packageId, installedVersion, lockReason, lockId, unpackedPath, config, locks);
        if (result == packagemanager::SUCCESS) {
            // Lock Runtime
            auto it = mState.find({packageId, installedVersion});
            if (it != mState.end()) {
                auto &state = it->second;
                const string &version = it->first.second;
                state.additionalLocks.clear();
                string runtimeId, runtimeVersion;
                bool runtimeLocked = false;
                const string &rtPackageId = state.runtimeApp.first;
                const string &rtVersion = state.runtimeApp.second;
                if (!rtPackageId.empty() && !rtVersion.empty()) {
                    string rtUnpackedPath;
                    Exchange::IPackageHandler::AdditionalLock lock;
                    lock.packageId = rtPackageId;
                    lock.version  = rtVersion;
                    state.additionalLocks.emplace_back(lock);

                    #ifdef USE_LIBPACKAGE_RALF
                    uint32_t lockId = 0;
                    result = LockPackage(rtPackageId, rtVersion, lockReason, lockId, rtUnpackedPath, config, locks);
                    if (result == packagemanager::SUCCESS) {
                        runtimeLocked = true;
                        if (!updateRuntimeConfigString(state.runtimeConfigPayload, "runtimePath", config.runtimePath)) {   // XXX: find better way
                            result = Core::ERROR_GENERAL;
                        } else {
                            LOGDBG("Locked runtime. id: %s:%s ", rtPackageId.c_str(), rtVersion.c_str());
                        }
                    }
                    #else
                        LOGWARN("Not runtime locking in old libpackage");
                    #endif
                    runtimeId = rtPackageId;
                    runtimeVersion = rtVersion;
                } else {
                    LOGDBG("No runtime for '%s:%s' , trying to fetch from additionalLocks", packageId.c_str(), version.c_str());
                    if (!locks.empty())
                    {
                        packagemanager::NameValue nv = locks[0];
                        runtimeId = nv.first;
                        runtimeVersion = nv.second;
                        LOGDBG("additional lock packageId: %s version: %s", runtimeId.c_str(), runtimeVersion.c_str());
                    }
                    else
                    {
                        LOGWARN("No additional locks found for '%s:%s'", packageId.c_str(), version.c_str());
                    }
                }
                if (result != Core::ERROR_NONE) {
                    if (runtimeLocked) {
                        UnlockPackage(rtPackageId, rtVersion);
                    }
                    UnlockPackage(packageId, version);
                    state.additionalLocks.clear();
                    runtimeConfigPayload.clear();
                    unpackedPath.clear();
                    appMetadata = nullptr;
                    return result;
                }

                recordAndPublishTelemetryData(TELEMETRY_MARKER_LAUNCH_TIME,
                                                            packageId,
                                                            requestTime,
                                                            runtimeId.empty() ? "" : runtimeId,
                                                            runtimeVersion.empty() ? "" : runtimeVersion);

                LOGDBG("Locked. id: %s ver: %s lock count:%d additionalLocks=%zu", packageId.c_str(), version.c_str(), state.mLockCount, state.additionalLocks.size());
                if (1 == state.mLockCount) {
                    state.unpackedPath = unpackedPath;
                } else {
                    unpackedPath = state.unpackedPath;
                }
                if (!updateRuntimeConfigString(state.runtimeConfigPayload, "unpackedPath", state.unpackedPath) ||
                    !updateRuntimeConfigString(state.runtimeConfigPayload, "packageVersion", version)) {
                    if (runtimeLocked) {
                        UnlockPackage(rtPackageId, rtVersion);
                    }
                    UnlockPackage(packageId, version);
                    state.additionalLocks.clear();
                    runtimeConfigPayload.clear();
                    unpackedPath.clear();
                    appMetadata = nullptr;
                    return Core::ERROR_GENERAL;
                }
                runtimeConfigPayload = state.runtimeConfigPayload;
                appMetadata = Core::Service<RPC::IteratorType<Exchange::IPackageHandler::ILockIterator>>::Create<Exchange::IPackageHandler::ILockIterator>(state.additionalLocks);
                string appPath;
                string runtimePath;
                getRuntimeConfigString(state.runtimeConfigPayload, "appPath", appPath);
                getRuntimeConfigString(state.runtimeConfigPayload, "runtimePath", runtimePath);
                LOGDBG("%s:%s appPath: %s runtimePath: %s", packageId.c_str(), version.c_str(), appPath.c_str(), runtimePath.c_str());
            } else {
                LOGERR("Package: %s Not found", packageId.c_str());    // This should never happen
            }
        }

        LOGDBG("result: %" PRIu32, result);
        return result;
    }

    Core::hresult PackageManagerImplementation::LockPackage(
        const string &packageId, const string &version, const Exchange::IPackageHandler::LockReason &lockReason,
        uint32_t &lockId, string &unpackedPath, packagemanager::ConfigMetaData &config, packagemanager::NameValues &locks
        )
    {
        Core::hresult result = Core::ERROR_NONE;

        std::lock_guard<std::recursive_mutex> lock(mtxState);
        auto it = mState.find( { packageId, version } );
        if (it != mState.end()) {
            auto &state = it->second;
            bool locked = (state.mLockCount > 0);
            LOGDBG("id: %s ver: %s locked: %d runtimeType: '%s'", packageId.c_str(), version.c_str(), locked, state.runtimeType.c_str());
            if (locked)  {
                if (getRuntimeConfigString(state.runtimeConfigPayload, "runtimePath", config.runtimePath)) {
                    lockId = ++state.mLockCount;
                } else {
                    result = Core::ERROR_GENERAL;
                }
            } else {
                packagemanager::Result pmResult = packageImpl->Lock(packageId, version, unpackedPath, config, locks);
                LOGDBG("unpackedPath: %s PackageImpl::Lock result: %d", unpackedPath.c_str(), pmResult);
                if (pmResult == packagemanager::SUCCESS) {
                    // save the new config in state
                    string runtimeConfigPayload;
                    if (getRuntimeConfig(config, runtimeConfigPayload)) {
                        if (!config.ralfPkgPath.empty()) {
                            addApplicationLifecycle(packageId, config.ralfPkgPath, runtimeConfigPayload);
                        }
                        state.runtimeConfigPayload = std::move(runtimeConfigPayload);
                        lockId = ++state.mLockCount;
                        LOGDBG("Locked. id: %s ver: %s additionalLocks=%zu", packageId.c_str(), version.c_str(), state.additionalLocks.size());
                    } else {
                        packageImpl->Unlock(packageId, version);
                        result = Core::ERROR_GENERAL;
                    }
                } else {
                    LOGERR("Lock Failed id: %s ver: %s", packageId.c_str(), version.c_str());
                    result = Core::ERROR_GENERAL;
                }
            }
            LOGERR("Package: '%s:%s' lock count: %" PRIu32, packageId.c_str(), version.c_str(), state.mLockCount);
        } else {
            LOGERR("Package: %s Version: %s Not found", packageId.c_str(), version.c_str());
            result = Core::ERROR_INVALID_PARAMETER;
        }

        return result;
    }

    bool PackageManagerImplementation::getRuntimeConfigString(const string &runtimeConfigPayload, const string &key, string &value)
    {
        Utils::RuntimeConfigPayload payload;
        string error;
        bool present = false;
        if (!payload.Parse(runtimeConfigPayload, error) || !payload.GetString(key, value, present, error)) {
            LOGERR("Failed to read runtime configuration property '%s': %s", key.c_str(), error.c_str());
            return false;
        }
        return present;
    }

    bool PackageManagerImplementation::getRuntimeConfigUnsigned(const string &runtimeConfigPayload, const string &key, uint64_t &value)
    {
        Utils::RuntimeConfigPayload payload;
        string error;
        bool present = false;
        if (!payload.Parse(runtimeConfigPayload, error) || !payload.GetUnsigned(key, value, present, error)) {
            LOGERR("Failed to read runtime configuration property '%s': %s", key.c_str(), error.c_str());
            return false;
        }
        return present;
    }

    bool PackageManagerImplementation::updateRuntimeConfigString(string &runtimeConfigPayload, const string &key, const string &value)
    {
        Utils::RuntimeConfigPayload payload;
        string updatedPayload;
        string error;
        if (!payload.Parse(runtimeConfigPayload, error)) {
            LOGERR("Failed to parse runtime configuration: %s", error.c_str());
            return false;
        }
        payload.SetString(key, value);
        if (!payload.Serialize(updatedPayload, error)) {
            LOGERR("Failed to serialize runtime configuration: %s", error.c_str());
            return false;
        }
        runtimeConfigPayload = std::move(updatedPayload);
        return true;
    }

    namespace {
        bool readJsonObjectFile(const string &path, JsonObject &object)
        {
            std::ifstream file(path);
            if (!file.is_open()) {
                return false;
            }
            std::stringstream contents;
            contents << file.rdbuf();
            return object.FromString(contents.str());
        }
    }

    // Copies the locked package's urn:rdk:config:application-lifecycle metadata, unchanged,
    // into the payload as "applicationLifecycle". Failures leave the payload untouched.
    void PackageManagerImplementation::addApplicationLifecycle(const string &packageId, const string &ralfPkgPath, string &runtimeConfigPayload)
    {
        static const char *kLifecycleUrn = "urn:rdk:config:application-lifecycle";

        JsonObject packageList;
        if (!readJsonObjectFile(ralfPkgPath, packageList) || !packageList.HasLabel("packages") ||
            (packageList["packages"].Content() != JsonValue::type::ARRAY)) {
            LOGWARN("Lifecycle metadata unavailable for %s: cannot read package list '%s'", packageId.c_str(), ralfPkgPath.c_str());
            return;
        }

        const JsonArray packages = packageList["packages"].Array();
        for (uint16_t index = 0; index < packages.Length(); ++index) {
            if (packages[index].Content() != JsonValue::type::OBJECT) {
                continue;
            }
            const JsonObject entry = packages[index].Object();
            if (!entry.HasLabel("pkgMetaDataPath") || (entry["pkgMetaDataPath"].Content() != JsonValue::type::STRING)) {
                continue;
            }
            const string metadataPath = entry["pkgMetaDataPath"].String();
            JsonObject metadata;
            if (!readJsonObjectFile(metadataPath, metadata)) {
                LOGWARN("Lifecycle metadata: cannot read package metadata '%s'", metadataPath.c_str());
                continue;
            }
            if (!metadata.HasLabel("id") || (metadata["id"].Content() != JsonValue::type::STRING) ||
                (metadata["id"].String() != packageId)) {
                continue;
            }
            if (!metadata.HasLabel("configuration") || (metadata["configuration"].Content() != JsonValue::type::OBJECT)) {
                return;
            }
            const JsonObject configuration = metadata["configuration"].Object();
            if (!configuration.HasLabel(kLifecycleUrn)) {
                return;
            }
            if (configuration[kLifecycleUrn].Content() != JsonValue::type::OBJECT) {
                LOGWARN("Lifecycle metadata for %s is not an object; ignoring", packageId.c_str());
                return;
            }

            string lifecycle;
            Utils::RuntimeConfigPayload payload;
            string updatedPayload;
            string error;
            if (!configuration[kLifecycleUrn].Object().ToString(lifecycle) || !payload.Parse(runtimeConfigPayload, error) ||
                !payload.SetObject("applicationLifecycle", lifecycle, error) || !payload.Serialize(updatedPayload, error)) {
                LOGWARN("Failed to add lifecycle metadata for %s: %s", packageId.c_str(), error.c_str());
                return;
            }
            runtimeConfigPayload = std::move(updatedPayload);
            return;
        }
        LOGWARN("Lifecycle metadata unavailable for %s: no metadata with a matching id in '%s'", packageId.c_str(), ralfPkgPath.c_str());
    }

    // copy values from libpackage
    bool PackageManagerImplementation::getRuntimeConfig(const packagemanager::ConfigMetaData &config, string &runtimeConfigPayload)
    {
        Utils::RuntimeConfigPayload payload;
        payload.SetBoolean("dial", config.dial);
        payload.SetString("dialId", config.dialId);
        payload.SetBoolean("wanLanAccess", config.wanLanAccess);
        payload.SetBoolean("thunder", config.thunder);
        payload.SetInteger("systemMemoryLimit", config.systemMemoryLimit);
        payload.SetInteger("gpuMemoryLimit", config.gpuMemoryLimit);
        payload.SetStringArray("envVariables", config.envVars);
        payload.SetUnsigned("userId", config.userId ? config.userId : userId);
        payload.SetUnsigned("groupId", config.groupId ? config.groupId : groupId);
        payload.SetUnsigned("dataImageSize", config.dataImageSize);
        payload.SetStringArray("fkpsFiles", std::vector<string>(config.fkpsFiles.begin(), config.fkpsFiles.end()));
        string capabilities = config.capabilities;
        // Preserve legacy runtimePackage->runtime()=="runtime/html" intent without schema changes.
        if ("html" == config.runtimeType)
        {
            const std::string runtimeHtmlCapability = "runtime-html";
            if (capabilities.find(runtimeHtmlCapability) == std::string::npos)
            {
                if (!capabilities.empty())
                {
                    capabilities += ",";
                }
                capabilities += runtimeHtmlCapability;
            }
        }
        payload.SetString("capabilities", capabilities);
        payload.SetString("appType", config.appType == packagemanager::ApplicationType::SYSTEM ? "SYSTEM" : "INTERACTIVE");
        payload.SetString("appPath", config.appPath);
        payload.SetString("command", config.command);
        payload.SetString("runtimePath", config.runtimePath);

        std::vector<string> logLevels;
        if (!config.logLevels.empty()) {
            JsonArray levels;
            if (!levels.FromString(config.logLevels)) {
                LOGERR("Failed to parse logLevels as JsonArray");
                return false;
            }
            logLevels.reserve(levels.Length());
            for (uint16_t index = 0; index < levels.Length(); ++index) {
                if (levels[index].Content() != JsonValue::type::STRING) {
                    LOGERR("Failed to parse logLevels as string array");
                    return false;
                }
                logLevels.emplace_back(levels[index].String());
            }
        }
        payload.SetStringArray("logLevels", logLevels);
        payload.SetString("logFilePath", config.logFilePath);
        payload.SetBoolean("enableDebugger", false);
        payload.SetUnsigned("logFileMaxSize", 0);
        payload.SetBoolean("mapi", false);
        payload.SetBoolean("resourceManagerClientEnabled", false);
        payload.SetString("ralfPkgPath", config.ralfPkgPath);

        string error;
        if (!payload.Serialize(runtimeConfigPayload, error)) {
            LOGERR("Failed to serialize runtime configuration: %s", error.c_str());
            return false;
        }
        return true;
    }

    Core::hresult PackageManagerImplementation::Unlock(const string &packageId)
    {
        /* Get current timestamp at the start of Lock for telemetry */
        time_t requestTime = getCurrentTimestamp();
        Core::hresult result = Core::ERROR_NONE;
        LOGDBG("id: %s", packageId.c_str());
        CHECK_CACHE()

        std::lock_guard<std::recursive_mutex> lock(mtxState);
#ifdef USE_LIBPACKAGE_RALF
        StateKey runtime;
        const auto pending = mPendingRuntimeUnlocks.find(packageId);
        bool releaseRuntime = pending != mPendingRuntimeUnlocks.end();
        if (pending != mPendingRuntimeUnlocks.end()) {
            runtime = pending->second;
            LOGINFO("Retrying runtime unlock for package %s: %s:%s",
                packageId.c_str(), runtime.first.c_str(), runtime.second.c_str());
        }
        // Lock() prevents new holders until this dependency-only cleanup completes.
        if (pending == mPendingRuntimeUnlocks.end())
#endif
        {
            // Without a version, release the stale (upgraded-away) version first, else the only locked one.
            auto locked = FindLockedState(packageId);
            if (locked == mState.end()) {
                LOGERR("No lock for package: %s", packageId.c_str());
                const auto known = mState.lower_bound({packageId, string()});
                return known != mState.end() && known->first.first == packageId
                    ? Core::ERROR_GENERAL : Core::ERROR_INVALID_PARAMETER;
            }
            const string version = locked->first.second;
#ifdef USE_LIBPACKAGE_RALF
            const uint32_t lockCount = locked->second.mLockCount;
            runtime = locked->second.runtimeApp;
#endif
            result = UnlockPackage(packageId, version);
            bool applicationReleased = result == Core::ERROR_NONE;
#ifdef USE_LIBPACKAGE_RALF
            applicationReleased = locked->second.mLockCount < lockCount;
            releaseRuntime = applicationReleased;
#endif
            if (applicationReleased) {
                processBlockedPackage(packageId, version);
            }
        }
#ifdef USE_LIBPACKAGE_RALF
        if (releaseRuntime && !runtime.first.empty()) {
            LOGDBG("Unlocking runtime %s:%s", runtime.first.c_str(), runtime.second.c_str());
            const auto runtimeState = mState.find(runtime);
            const uint32_t lockCount = runtimeState != mState.end() ? runtimeState->second.mLockCount : 0;
            const Core::hresult runtimeResult = UnlockPackage(runtime.first, runtime.second);
            // Metadata cleanup may fail after the backend has already released the reference.
            if ((runtimeResult == Core::ERROR_NONE) ||
                (runtimeState != mState.end() && runtimeState->second.mLockCount < lockCount)) {
                processBlockedPackage(runtime.first, runtime.second);
                mPendingRuntimeUnlocks.erase(packageId);
            } else {
                mPendingRuntimeUnlocks[packageId] = runtime;
                LOGERR("Runtime unlock pending for package %s: %s:%s status=%d",
                    packageId.c_str(), runtime.first.c_str(), runtime.second.c_str(), runtimeResult);
            }
            if (result == Core::ERROR_NONE) {
                result = runtimeResult;
            }
        }
#endif

        if (Core::ERROR_NONE == result)
        {
            recordAndPublishTelemetryData(TELEMETRY_MARKER_CLOSE_TIME,
                                                       packageId,
                                                       requestTime);
        }

        return result;
    }

    Core::hresult PackageManagerImplementation::UnlockPackage(const string &packageId, const string &version)
    {
        Core::hresult result = Core::ERROR_NONE;
        std::lock_guard<std::recursive_mutex> lock(mtxState);
        auto it = mState.find( { packageId, version } );
        if (it != mState.end()) {
            auto &state = it->second;
            if (state.mLockCount) {
                LOGDBG("id: %s ver: %s lock count:%d state:%d", packageId.c_str(), version.c_str(),
                    state.mLockCount, (int) state.installState);
                if (state.mLockCount == 1) {
                    packagemanager::Result pmResult = packageImpl->Unlock(packageId, version);
                    if (pmResult == packagemanager::SUCCESS) {
                        state.mLockCount = 0;
                        LOGDBG("Unlock %s:%s Success", packageId.c_str(), version.c_str());
                        if (!updateRuntimeConfigString(state.runtimeConfigPayload, "runtimePath", "")) {
                            result = Core::ERROR_GENERAL;
                        }
                    } else {
                        LOGERR("Unlock %s:%s Failed", packageId.c_str(), version.c_str());
                        result = Core::ERROR_GENERAL;
                    }
                } else {
                    --state.mLockCount;
                }
            } else {
                LOGERR("Never Locked (mLockCount is 0) id: %s ver: %s", packageId.c_str(), version.c_str());
                result = Core::ERROR_GENERAL;
            }
            LOGDBG("id: %s ver: %s lock count:%d", packageId.c_str(), version.c_str(), state.mLockCount);
        } else {
            LOGERR("Package: %s Version: %s Not found", packageId.c_str(), version.c_str());
            result = Core::ERROR_INVALID_PARAMETER;
        }

        return result;
    }

    Core::hresult PackageManagerImplementation::processBlockedPackage(const string &packageId, const string &version)
    {
        Core::hresult result = Core::ERROR_NONE;
        string blockedVer = GetBlockedVersion(packageId);

        auto it = mState.find( { packageId, version } );
        if (it != mState.end() && it->second.mLockCount) {
            LOGINFO("Package %s:%s is still locked", packageId.c_str(), version.c_str());
            return result;
        }
        auto itBlocked = mState.find( { packageId, blockedVer } );
        if (itBlocked != mState.end()) {
            auto &stateBlocked = itBlocked->second;
            LOGDBG("blockedVer: '%s' state: %d", blockedVer.c_str(), (unsigned) stateBlocked.installState);
            stateBlocked.unpackedPath = "";
            if (stateBlocked.installState == InstallState::UNINSTALL_BLOCKED) {
                string errorReason;
                if (Uninstall(packageId, errorReason) == Core::ERROR_NONE) {
                    LOGDBG("Blocked package uninstalled id: %s ver: %s", packageId.c_str(), blockedVer.c_str());
                } else {
                    LOGERR("Blocked package uninstall failed id: %s ver: %s", packageId.c_str(), blockedVer.c_str());
                }
            }
        }
        return result;
    }

    Core::hresult PackageManagerImplementation::GetLockedInfo(const string &packageId,
        string &unpackedPath, string& runtimeConfigPayload, string& gatewayMetadataPath, bool &locked)
    {
        CHECK_CACHE()
        Core::hresult result = Core::ERROR_NONE;

        LOGDBG("id: %s", packageId.c_str());
        std::lock_guard<std::recursive_mutex> lock(mtxState);
        auto it = FindLockedState(packageId);
        if (it == mState.end()) {
            it = mState.find({packageId, GetInstalledVersion(packageId)});
        }
        if (it != mState.end()) {
            auto &state = it->second;
            unpackedPath = state.unpackedPath;
            if (!updateRuntimeConfigString(state.runtimeConfigPayload, "unpackedPath", state.unpackedPath)) {
                result = Core::ERROR_GENERAL;
                runtimeConfigPayload.clear();
            } else {
                runtimeConfigPayload = state.runtimeConfigPayload;
            }
            locked = (state.mLockCount > 0);
            LOGDBG("id: %s lock count:%d", packageId.c_str(), state.mLockCount);
        } else {
            LOGERR("Package: %s Not found", packageId.c_str());
            result = Core::ERROR_INVALID_PARAMETER;
        }
        return result;
    }

    Core::hresult PackageManagerImplementation::GetConfigForPackage(const string &fileLocator, string& id, string &version, string& config)
    {
        CHECK_CACHE()
        Core::hresult result = Core::ERROR_GENERAL;

        if (fileLocator.empty())
        {
            return Core::ERROR_INVALID_SIGNATURE;
        }

	    packagemanager::ConfigMetaData metadata;
        packagemanager::Result pmResult = packageImpl->GetFileMetadata(fileLocator, id, version, metadata);
        if (pmResult == packagemanager::SUCCESS)
        {
            result = getRuntimeConfig(metadata, config) ? Core::ERROR_NONE : Core::ERROR_GENERAL;
        }
        return result;
    }

    // Internal functions
    void PackageManagerImplementation::InitializeState()
    {
        LOGDBG("entry");
        const time_t cacheInitStartTime = getCurrentTimestamp();
        std::string backend("legacy");
        #ifdef USE_LIBPACKAGE_RALF
        backend = "ralf";
        #endif
        #if !defined(UNIT_TEST) && !defined(ENABLE_NATIVEBUILD)
	    PluginHost::ISubSystem* subSystem = mCurrentservice->SubSystems();
        if (subSystem != nullptr) {
            subSystem->Set(PluginHost::ISubSystem::NOT_INSTALLATION, nullptr);
        }
	    #endif

	    #if defined(UNIT_TEST)
        packageImpl = packagemanager::IPackageImplDummy::instance();
        #else
	    packageImpl = packagemanager::IPackageImpl::instance();
        #endif

        packagemanager::ConfigMetadataArray aConfigMetadata;
        packagemanager::Result pmResult = packageImpl->Initialize(configStr, aConfigMetadata);
        LOGDBG("aConfigMetadata.count:%zu pmResult=%d", aConfigMetadata.size(), pmResult);
        std::lock_guard<std::recursive_mutex> lock(mtxState);
        populateRuntime(aConfigMetadata);
        for (auto it = aConfigMetadata.begin(); it != aConfigMetadata.end(); ++it ) {
            StateKey key = it->first;
            auto config = it->second;
            State state;
            if (!getRuntimeConfig(config, state.runtimeConfigPayload)) {
                LOGERR("Failed to create runtime configuration payload for package %s:%s", key.first.c_str(), key.second.c_str());
                continue;
            }
            state.digest = config.md5Hash;
            state.installState = InstallState::INSTALLED;
            state.runtimeType = config.runtimeType;
            if (config.mimeType.find("runtime") == 0)
            {
                state.packageType = "runtime";
            }
            else if (packagemanager::ApplicationType::SYSTEM == config.appType)
            {
                state.packageType = "system";
            }
            else
            {
                const auto sep = config.mimeType.find('/');
                state.packageType = (sep != std::string::npos) ? config.mimeType.substr(0, sep) : config.mimeType;
            }
            std::map<std::string, std::pair<std::string, std::string>>::iterator it2 = runtimeMap.find(state.runtimeType);
            if (it2 != runtimeMap.end()) {
                state.runtimeApp = it2->second;
                //LOGDBG("packageId: %s runtimeApp: %s", key.first.c_str(), state.runtimeApp.c_str());
            } else {
                LOGDBG("Runtime not found for %s type: %s", key.first.c_str(), state.runtimeType.c_str());
            }
            mState.insert( { key, state } );
        }

        cacheInitialized = true;
        if (writeReadyMarker()) {
            LOGINFO("PackageManager marker file created");
        } else {
            LOGERR("Failed to create PackageManager marker file");
        }


        #if !defined(UNIT_TEST) && !defined(ENABLE_NATIVEBUILD)
            if (subSystem != nullptr) {
                subSystem->Set(PluginHost::ISubSystem::INSTALLATION, nullptr);
            }
	    #endif

          const int packageCount = static_cast<int>(mState.size());
          recordAndPublishTelemetryData(TELEMETRY_MARKER_PACKAGE_CACHE_INIT_TIME,
                                                  "CacheInitTimeInternal",
                                                  cacheInitStartTime,
                                                  "",
                                                  "",
                                                  packageCount,
                                                  backend);

        LOGDBG("exit");
    }

    void PackageManagerImplementation::populateRuntime(packagemanager::ConfigMetadataArray& aConfigMetadata)
    {
        LOGDBG("entry");
        for (auto it = aConfigMetadata.begin(); it != aConfigMetadata.end(); ++it ) {
            packagemanager::ConfigMetadataKey key = it->first;
            packagemanager::ConfigMetaData config = it->second;
            if (config.mimeType.find("runtime") == 0) {
                    std::string type;
                    auto pos = config.mimeType.find("/");
                    if (pos != std::string::npos) {
                        type = config.mimeType.substr(pos+1);
                    }
                    LOGDBG("Runtime: '%s' %s", type.c_str(), key.first.c_str() );

                    runtimeMap.insert({type, key});
            }
        }
        LOGDBG("Runtime size: %zu", runtimeMap.size());
    }

    void PackageManagerImplementation::downloader(int n)
    {
        InitializeState();
        while(!done) {
            auto di = getNext();
            if (di == nullptr) {
                LOGTRACE("Waiting ... ");
                std::unique_lock<std::mutex> lock(mMutex);
                cv.wait(lock, [this] { return done || (mDownloadQueue.size() > 0); });
            } else {
                HttpClient::Status status = HttpClient::Status::Success;
                int waitTime = 1;
                for (int i = 0; i < di->GetRetries(); i++) {
                    if (i) {
                        waitTime = nextRetryDuration(waitTime);
                        LOGDBG("waitTime=%d retry %d/%d", waitTime, i, di->GetRetries());
                        std::this_thread::sleep_for(std::chrono::seconds(waitTime));
                        // XXX: retrying because of server error, Cancel ?!
                        if (di->Cancelled()) {
                            break;
                        }
                    }
                    LOGDBG("Downloading id=%s url=%s file=%s rateLimit=%ld",
                        di->GetId().c_str(), di->GetUrl().c_str(), di->GetFileLocator().c_str(), di->GetRateLimit());
                    std::chrono::steady_clock::time_point begin = std::chrono::steady_clock::now();
                    status = mHttpClient->downloadFile(di->GetUrl(), di->GetFileLocator(), di->GetRateLimit(), mDownloadDirectoryFd);
                    std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now();
                    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(end - begin).count();
                    if (elapsed) {
                        /*LOGDBG("Download status=%d code=%ld time=%ld ms", status,
                            mHttpClient->getStatusCode(),
                            elapsed);*/
                    }
                    if ( status == HttpClient::Status::Success || mHttpClient->getStatusCode() == 404) {  // XXX: other status codes
                        break;
                    }
                }

                if (mHttpClient->getStatusCode() == 404) {
                    status = HttpClient::Status::HttpError;
                }
                DownloadReason reason = DownloadReason::NONE;
                switch (status) {
                    case HttpClient::Status::DiskError: reason = DownloadReason::DISK_PERSISTENCE_FAILURE; break;
                    case HttpClient::Status::HttpError: reason = DownloadReason::DOWNLOAD_FAILURE; break;
                    default: break; /* Do nothing */
                }
                NotifyDownloadStatus(di->GetId(), di->GetFileLocator(), reason);
                mInprogressDownload.reset();
            }
        }
    }

    Core::hresult PackageManagerImplementation::Install(const string &packageId, const string &version,
        const packagemanager::NameValues &keyValues, const string &fileLocator,
        State& state
        )
    {
        Core::hresult result = Core::ERROR_GENERAL;

        if (nullptr == mStorageManagerObject) { // XXX: Delayed instantiation is a bad idea
            if (Core::ERROR_NONE != createStorageManagerObject()) {
                LOGERR("Failed to create StorageManager");
            }
        }
        ASSERT (nullptr != mStorageManagerObject);
        if (nullptr != mStorageManagerObject) {
            // Step 1: Install the package first
            packagemanager::ConfigMetaData config;
            packagemanager::Result pmResult = packageImpl->Install(packageId, version, keyValues, fileLocator, config);
            
            if (pmResult == packagemanager::SUCCESS) {
                LOGINFO("Package installation successful, now creating storage");

                // Populate state from returned config (mirrors InitializeState())
                uint64_t cachedDataImageSize = 0;
                if (!state.runtimeConfigPayload.empty()) {
                    getRuntimeConfigUnsigned(state.runtimeConfigPayload, "dataImageSize", cachedDataImageSize);
                }
                packagemanager::ConfigMetaData payloadConfig = config;
                if ((0U == payloadConfig.dataImageSize) && (0U != cachedDataImageSize)) {
                    LOGWARN("Install metadata omitted dataImageSize for %s:%s; preserving cached value %" PRIu64,
                        packageId.c_str(), version.c_str(), cachedDataImageSize);
                    payloadConfig.dataImageSize = static_cast<decltype(payloadConfig.dataImageSize)>(cachedDataImageSize);
                }
                if (!getRuntimeConfig(payloadConfig, state.runtimeConfigPayload)) {
                    LOGERR("Failed to create runtime configuration payload for packageId: %s", packageId.c_str());
                    state.installState = InstallState::INSTALL_FAILURE;
                    state.failReason = FailReason::INVALID_METADATA_FAILURE;
                    packageImpl->Uninstall(packageId);
                    NotifyInstallStatus(packageId, version, state);
                    return Core::ERROR_GENERAL;
                }
                state.digest = config.md5Hash;
                state.runtimeType = config.runtimeType;
                if (config.mimeType.find("runtime") == 0)
                {
                    state.packageType = "runtime";
                }
                else if (packagemanager::ApplicationType::SYSTEM == config.appType)
                {
                    state.packageType = "system";
                }
                else
                {
                    const auto sep = config.mimeType.find('/');
                    state.packageType = (sep != std::string::npos) ? config.mimeType.substr(0, sep) : config.mimeType;
                }
                std::map<std::string, std::pair<std::string, std::string>>::iterator itRuntime = runtimeMap.find(state.runtimeType);
                if (itRuntime != runtimeMap.end()) {
                    state.runtimeApp = itRuntime->second;
                } else {
                    LOGDBG("Runtime not found for packageId: %s type: %s", packageId.c_str(), state.runtimeType.c_str());
                }

                // Set state based on Install() result
                state.installState = InstallState::INSTALLED;
                result = Core::ERROR_NONE;
                
                // Step 2: Create storage only after successful installation
                string path = "";
                string errorReason = "";
                if(mStorageManagerObject->CreateStorage(packageId, STORAGE_MAX_SIZE, path, errorReason) == Core::ERROR_NONE) {
                    LOGINFO("CreateStorage successful, path [%s]", path.c_str());
                    LOGDBG("Package: %s Version: %s installed successfully", packageId.c_str(), version.c_str());
                } else {
                    LOGERR("CreateStorage failed after successful Install, errorReason [%s]", errorReason.c_str());
                    state.installState = InstallState::INSTALL_FAILURE;
                    state.failReason = FailReason::PERSISTENCE_FAILURE;
                    
                    // Rollback: Uninstall the package since storage creation failed
                    LOGWARN("Rolling back package installation due to storage creation failure");
                    packagemanager::Result uninstallResult = packageImpl->Uninstall(packageId);
                    if (uninstallResult != packagemanager::SUCCESS) {
                        LOGERR("Failed to rollback uninstall for packageId: %s", packageId.c_str());
                        LOGWARN("Package artifacts may remain at /opt/apps/ without persistent storage");
                        result = Core::ERROR_GENERAL;
                    } else {
                        LOGINFO("Successfully rolled back installation for packageId: %s", packageId.c_str());
                        result = Core::ERROR_GENERAL;
                    }
                }
                // Send notification after CreateStorage attempt
                NotifyInstallStatus(packageId, version, state);
            } else {
                // Package installation failed, no storage created
                state.installState = InstallState::INSTALL_FAILURE;
                switch (pmResult) {
                    case packagemanager::Result::VERSION_MISMATCH:
                        state.failReason = FailReason::PACKAGE_MISMATCH_FAILURE;
                        break;
                    case packagemanager::Result::PERSISTENCE_FAILURE:
                        state.failReason = FailReason::PERSISTENCE_FAILURE;
                        break;
                    case packagemanager::Result::VERIFICATION_FAILURE:
                        state.failReason = FailReason::SIGNATURE_VERIFICATION_FAILURE;
                        break;
                    default:
                        state.failReason = FailReason::GENERAL_FAILURE;
                }
                LOGERR("Install failed reason %s", getFailReason(state.failReason).c_str());
                LOGDBG("Package: %s Version: %s result=%d", packageId.c_str(), version.c_str(), result);
                NotifyInstallStatus(packageId, version, state);
            }
        }

        return result;
    }

    Core::hresult PackageManagerImplementation::GetRunningApplicationsUsingPackage(const string &packageId, string& applicationIds)
    {
        std::lock_guard<std::recursive_mutex> lock(mtxState);
        CHECK_CACHE()
        // libpackage already returns the ids serialized as a JSON array string.
        const packagemanager::Result result = packageImpl->GetRunningApplicationsUsingPackage(packageId, applicationIds);
        if (packagemanager::SUCCESS != result) {
            LOGERR("Failed to get running applications for packageId '%s': %d", packageId.c_str(), static_cast<int>(result));
            return Core::ERROR_GENERAL;
        }
        return Core::ERROR_NONE;
    }

    void PackageManagerImplementation::NotifyDownloadStatus(const string& id, const string& locator, const DownloadReason reason)
    {

        std::list<Exchange::IPackageDownloader::PackageInfo> packageInfoList;
        Exchange::IPackageDownloader::PackageInfo packageInfo;
        packageInfo.downloadId = id;
        packageInfo.fileLocator = locator;
        packageInfo.reason = reason;
        packageInfoList.emplace_back(packageInfo);

        Exchange::IPackageDownloader::IPackageInfoIterator* packageInfoIterator = Core::Service<RPC::IteratorType<Exchange::IPackageDownloader::IPackageInfoIterator>>::Create<Exchange::IPackageDownloader::IPackageInfoIterator>(packageInfoList);

        mAdminLock.Lock();
        for (auto notification: mDownloaderNotifications) {
            notification->OnAppDownloadStatus(packageInfoIterator);
            LOGTRACE();
        }
        mAdminLock.Unlock();
    }

    PackageManagerImplementation::StateMap::iterator PackageManagerImplementation::FindLockedState(const string &packageId)
    {
        // A lock on any version other than the installed one is stale (upgraded away, or a failed
        // reinstall of an old version), so it is released before the current version's lock.
        const string installedVersion = GetInstalledVersion(packageId);
        auto locked = mState.end();
        for (auto it = mState.lower_bound({packageId, string()}); it != mState.end() && it->first.first == packageId; ++it) {
            if (it->second.mLockCount) {
                if (it->first.second != installedVersion) {
                    return it;
                }
                locked = it;
            }
        }
        return locked;
    }

    void PackageManagerImplementation::NotifyInstallStatus(const string& id, const string& version, const State &state)
    {
        {
            std::lock_guard<std::recursive_mutex> lock(mtxState);
            mLastInstallState[id] = state.installState;
        }
        JsonArray list = JsonArray();
        JsonObject obj;
        obj["packageId"] = id;
        obj["version"] = version;
        obj["state"] = getInstallState(state.installState);
        if (!((state.installState == InstallState::INSTALLED) || (state.installState == InstallState::UNINSTALLED) ||
            (state.installState == InstallState::INSTALLING) || (state.installState == InstallState::UNINSTALLING))) {
            obj["failReason"] = getFailReason(state.failReason);
        }
        list.Add(obj);
        std::string jsonstr;
        if (!list.ToString(jsonstr)) {
            LOGERR("Failed to  stringify JsonArray");
        }

        LOGDBG("id: '%s; ver: '%s' state: %s", id.c_str(), version.c_str(), getInstallState(state.installState).c_str());
        mAdminLock.Lock();
        for (auto notification: mInstallNotifications) {
            notification->OnAppInstallationStatus(jsonstr);
            LOGTRACE();
        }
        mAdminLock.Unlock();
    }

    PackageManagerImplementation::DownloadInfoPtr PackageManagerImplementation::getNext()
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!mDownloadQueue.empty() && mInprogressDownload == nullptr) {
            mInprogressDownload = mDownloadQueue.front();
            mDownloadQueue.pop_front();
            LOGINFO("PM: Dequeued download request: id=%s queueDepth=%zu",
                    mInprogressDownload->GetId().c_str(), mDownloadQueue.size());
        }
        return mInprogressDownload;
    }
    Core::hresult PackageManagerImplementation::GetConfigForInstalledPackage(const string &packageId, string &config /* @out @opaque */)
    {
        CHECK_CACHE()
        Core::hresult result = Core::ERROR_GENERAL;

        if (packageId.empty())
        {
            return Core::ERROR_INVALID_PARAMETER;
        }

        string version;
        {
            std::lock_guard<std::recursive_mutex> lock(mtxState);
            version = GetInstalledVersion(packageId);
            if (version.empty()) {
                LOGERR("Package: %s has no current version in cache", packageId.c_str());
                return result;
            }
        }

        packagemanager::Result pmResult =
            packageImpl->GetInstalledPackageMetadata(packageId, version, config);
        if (pmResult == packagemanager::SUCCESS)
        {
            result = Core::ERROR_NONE;
        }
        return result;
    }
Core::hresult PackageManagerImplementation::GetConfigListForInstalledPackages(const string &filter, string &config /* @out @opaque */)
{
    CHECK_CACHE()
    Core::hresult result = Core::ERROR_GENERAL;

    config.clear();

    const packagemanager::Result pmResult = packageImpl->GetConfigListForInstalledPackages(filter, config);
    if (pmResult == packagemanager::SUCCESS)
    {
        result = Core::ERROR_NONE;
    }
    else
    {
        config.clear();
        LOGWARN("GetConfigListForInstalledPackages failed for filter '%s' (pmResult=%d)", filter.c_str(), static_cast<int>(pmResult));
    }

    return result;
}

Core::hresult PackageManagerImplementation::GetPackageSpecifierRuntimes(
    Exchange::IAppPackageConnector::IPackageSpecifierRuntimeIterator *&runtimes)
{
    runtimes = nullptr;
    if (!enablePackageSpecifierRuntimes)
    {
        return Core::ERROR_NOT_SUPPORTED;
    }

    CHECK_CACHE()
    packagemanager::PackageSpecifierRuntimeMap runtimeMap;
    std::vector<Exchange::IAppPackageConnector::PackageSpecifierRuntime> runtimeList;
    {
        std::lock_guard<std::recursive_mutex> lock(mtxState);
        const packagemanager::Result pmResult = packageImpl->GetPackageSpecifierRuntimes(runtimeMap);
        if (pmResult != packagemanager::SUCCESS)
        {
            return Core::ERROR_GENERAL;
        }
        for (const auto &runtime : runtimeMap)
        {
            Exchange::IAppPackageConnector::PackageSpecifierRuntime entry;
            entry.packageSpecifier = runtime.first;
            entry.packageId = runtime.second;
            runtimeList.emplace_back(std::move(entry));
        }
    }
    LOGINFO("Retrieved %zu package specifier runtimes", runtimeList.size());

    runtimes = Core::Service<RPC::IteratorType<
        Exchange::IAppPackageConnector::IPackageSpecifierRuntimeIterator>>::Create<Exchange::IAppPackageConnector::IPackageSpecifierRuntimeIterator>(runtimeList);
    return (runtimes != nullptr) ? Core::ERROR_NONE : Core::ERROR_GENERAL;
}

Core::hresult PackageManagerImplementation::SetPackageSpecifier(
    const string &packageSpecifier, const string &packageId)
{
    if (!enablePackageSpecifierRuntimes)
    {
        return Core::ERROR_NOT_SUPPORTED;
    }

    CHECK_CACHE()

    std::lock_guard<std::recursive_mutex> lock(mtxState);
    const string installedVersion = GetInstalledVersion(packageId);
    if (installedVersion.empty())
    {
        return Core::ERROR_UNKNOWN_KEY;
    }
    const packagemanager::Result pmResult = packageImpl->SetPackageSpecifierRuntime(packageSpecifier, packageId);
    return (pmResult == packagemanager::SUCCESS) ? Core::ERROR_NONE : Core::ERROR_GENERAL;
}
} // namespace Plugin
} // namespace WPEFramework
