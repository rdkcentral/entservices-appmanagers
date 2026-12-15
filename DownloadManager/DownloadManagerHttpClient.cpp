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

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <algorithm>
#include <cctype>
#include <iostream>
#include <string>
#include <math.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <unistd.h>

#include "Module.h"
#include "DownloadManagerHttpClient.h"

DownloadManagerHttpClient::DownloadManagerHttpClient()
    : curl(nullptr)
    , httpCode(0)
    , bCancel(false)
    , progress(0)
{
    //curl_global_init(CURL_GLOBAL_ALL);
    curl = curl_easy_init();
    if (curl)
    {
        LOGDBG("curl initialized");
    }
    else
    {
        LOGERR("curl initialize failed");
    }
 }

DownloadManagerHttpClient::~DownloadManagerHttpClient()
{
    std::lock_guard<std::mutex> lock(mHttpClientMutex);
    if (curl)
    {
        curl_easy_cleanup(curl);
    }
    //curl_global_cleanup();
}

bool DownloadManagerHttpClient::isSupportedUrl(const std::string& url)
{
    const size_t separator = url.find("://");
    if (std::string::npos == separator)
        return false;

    std::string scheme = url.substr(0, separator);
    std::transform(scheme.begin(), scheme.end(), scheme.begin(), [](unsigned char character) { return std::tolower(character); });
    return scheme == "http" || scheme == "https";
}

DownloadManagerHttpClient::Status DownloadManagerHttpClient::downloadFile(const std::string & url, const std::string & fileName, uint32_t rateLimit, int directoryFd)
{
    Status status = Status::HttpError;
    CURLcode cc = CURLE_FAILED_INIT;
    FILE *fp;

    std::unique_lock<std::mutex> lock(mHttpClientMutex);
    bCancel = false;
    progress = 0;
    httpCode = 0;
    curlCode = CURLE_FAILED_INIT;

    if (!isSupportedUrl(url))
        return Status::HttpError;

    if (curl)
    {
	status = Status::Success;
        /* Security: restrict protocols to HTTP(S) to prevent SSRF via file://, gopher:// etc. */
        (void) curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
        (void) curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
        (void) curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        LOGDBG("curl rateLimit set to %u", rateLimit);
        CURLcode rateLimit_ret = curl_easy_setopt(curl, CURLOPT_MAX_RECV_SPEED_LARGE, (curl_off_t)rateLimit);
        if (rateLimit_ret != CURLE_OK) {
            LOGWARN("Failed to set CURLOPT_MAX_RECV_SPEED_LARGE: %s", curl_easy_strerror(rateLimit_ret));
        }

        fp = nullptr;
        std::string filename;
        std::string tempName;
        if (directoryFd >= 0) {
            const size_t separator = fileName.find_last_of('/');
            filename = separator == std::string::npos ? fileName : fileName.substr(separator + 1);
            static std::atomic<uint32_t> tempCounter{0};
            int output = -1;
            for (int attempt = 0; attempt < 16 && output < 0; ++attempt) {
                tempName = "." + filename + ".part." + std::to_string(getpid()) + "." + std::to_string(tempCounter++);
                output = openat(directoryFd, tempName.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
                if (output < 0 && errno != EEXIST) {
                    break;
                }
            }
            if (output >= 0) {
                fp = fdopen(output, "wb");
                if (fp == nullptr) {
                    close(output);
                    (void) unlinkat(directoryFd, tempName.c_str(), 0);
                }
            }
        } else {
        struct stat existingTarget;
        if (lstat(fileName.c_str(), &existingTarget) == 0) {
            LOGERR("DM: Refusing existing download target: %s", fileName.c_str());
            return Status::DiskError;
        }

        int fd = open(fileName.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
        fp = (fd >= 0) ? fdopen(fd, "wb") : nullptr;
        if (fp == nullptr && fd >= 0) {
            close(fd);
            unlink(fileName.c_str());
        }
	}
        if (fp != NULL)
        {
            (void) curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_data);
            (void) curl_easy_setopt(curl, CURLOPT_WRITEDATA, fp);

            (void) curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
            (void) curl_easy_setopt(curl, CURLOPT_PROGRESSDATA, this);
            (void) curl_easy_setopt(curl, CURLOPT_PROGRESSFUNCTION, progressCb);

            /* Unlock before blocking call */
            lock.unlock();
            cc = curl_easy_perform(curl);
            /* Re-lock mutex after curl call */
            lock.lock();
            curl_easy_getinfo (curl, CURLINFO_RESPONSE_CODE, &httpCode);
            curlCode = cc;
            if (cc == CURLE_OK)
            {
                if (httpCode == 404) {
                    status = Status::HttpError;
                    LOGERR("Download %s Failed, code: %ld", fileName.c_str(),  httpCode);
                } else {
                    LOGDBG("Download %s Success", fileName.c_str());
            }
            }
            else
            {
                LOGERR("Download %s Failed error: %s code: %ld", fileName.c_str(), curl_easy_strerror(cc), httpCode);
                if ( cc == CURLE_WRITE_ERROR ) {
                    status = Status::DiskError;
                } else {
                    status = Status::HttpError;
                }
            }
            if (fclose(fp) != 0 && status == Status::Success) {
                LOGERR("Failed to finalize %s", fileName.c_str());
                status = Status::DiskError;
            }
            if (Status::Success == status && 400 <= httpCode) {
                 status = Status::HttpError;
            }
            if (directoryFd >= 0) {
                if (Status::Success == status) {
                    if (0 != renameat(directoryFd, tempName.c_str(), directoryFd, filename.c_str())) {
                        if (EEXIST == errno) {
                            LOGERR("Refusing to overwrite existing %s", filename.c_str());
                        } else {
                            LOGERR("Failed to publish %s to %s: errno=%d", tempName.c_str(), filename.c_str(), errno);
                        }
                        status = Status::DiskError;
                        (void) unlinkat(directoryFd, tempName.c_str(), 0);
                    }
                } else {
                    /* Remove the partial file so a retry starts from a clean state */
                    (void) unlinkat(directoryFd, tempName.c_str(), 0);
                }
            }
        }
        else
        {
            LOGERR("Failed to open %s", fileName.c_str());
            status = Status::DiskError;
        }
    }
    else
    {
        LOGERR("Download failed: CURL handle is unavailable");
    }

    return status;
}

size_t DownloadManagerHttpClient::progressCb(void *ptr, double dltotal, double dlnow, double ultotal, double ulnow)
{
    DownloadManagerHttpClient *pHttpClient = static_cast<DownloadManagerHttpClient *>(ptr);
    std::lock_guard<std::mutex> lock(pHttpClient->mHttpClientMutex);
    if (dltotal > 0.0)
    {
        // Divide first to avoid overflow with large file sizes
        double ratio = dlnow / dltotal;
        // Clamp to [0.0, 1.0] (also makes NaN fall back to 0.0)
        if (!(ratio >= 0.0)) {
            ratio = 0.0;
        } else if (ratio > 1.0) {
            ratio = 1.0;
        }
        uint8_t percent = static_cast<uint8_t>(ratio * 100.0);
        pHttpClient->progress = percent;
        //LOGDBG("%u%% completed dlnow=%f / dltotal=%f ulnow=%f / ultotal=%f", percent, dlnow, dltotal, ulnow, ultotal);
    }

    /* If cancel requested, return non-zero to abort curl_easy_perform */
    return pHttpClient->bCancel ? 1 : 0;
}

size_t DownloadManagerHttpClient::write_data(void *ptr, size_t size, size_t nmemb, FILE *stream) {
    // LOGTRACE("size=%ld nmemb=%ld", size, nmemb);
    return fwrite(ptr, size, nmemb, stream);
}

