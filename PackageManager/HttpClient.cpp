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

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <string>
#include <fcntl.h>
#include <algorithm>
#include <cctype>
#include <iostream>
#include <math.h>
#include <sys/stat.h>
#include <unistd.h>

#include "Module.h"

#include "HttpClient.h"

HttpClient::HttpClient() {
    //curl_global_init(CURL_GLOBAL_ALL);
    curl = curl_easy_init();
    if (curl) {
        LOGDBG("curl initialized");
    } else {
        LOGERR("curl initialize failed");
    }
 }

HttpClient::~HttpClient() {
    if (curl) {
        curl_easy_cleanup(curl);
    }
    //curl_global_cleanup();
}

bool HttpClient::isSupportedUrl(const std::string& url)
{
    const size_t separator = url.find("://");
    if (std::string::npos == separator)
        return false;

    std::string scheme = url.substr(0, separator);
    std::transform(scheme.begin(), scheme.end(), scheme.begin(), [](unsigned char character) { return std::tolower(character); });
    return scheme == "http" || scheme == "https";
}

HttpClient::Status
HttpClient::downloadFile(const std::string & url, const std::string & fileName, uint32_t rateLimit, int directoryFd) {
    Status status = Status::Success;
    CURLcode cc = CURLE_OK;
    FILE *fp;
    bCancel = false;
    progress = 0;
    httpCode = 0;

    if (!isSupportedUrl(url))
        return Status::HttpError;

    if (curl) {
        /* Security: restrict protocols to HTTPS (and HTTP as fallback) to prevent
         * SSRF via file://, gopher://, dict:// etc.  Also restrict redirect protocols
         * and disable following redirects to non-HTTP(S) targets. */
        (void) curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
        (void) curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
        (void) curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        setRateLimit(rateLimit);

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
                if (nullptr == fp) {
                    close(output);
                    (void) unlinkat(directoryFd, tempName.c_str(), 0);
                }
            }
        } else {
            fp = fopen(fileName.c_str(), "wb");
        }
        if (fp != NULL) {
            (void) curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_data);
            (void) curl_easy_setopt(curl, CURLOPT_WRITEDATA, fp);

            (void) curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
            (void) curl_easy_setopt(curl, CURLOPT_PROGRESSDATA, this);
            (void) curl_easy_setopt(curl, CURLOPT_PROGRESSFUNCTION, progressCb);

            cc = curl_easy_perform(curl);
            curl_easy_getinfo (curl, CURLINFO_RESPONSE_CODE, &httpCode);
            if (cc == CURLE_OK) {
                LOGDBG("Download %s Success", fileName.c_str());
            } else {
                LOGERR("Download %s Failed error: %s curl code: %d http code: %ld", fileName.c_str(), curl_easy_strerror(cc), cc, httpCode);
                if ( cc == CURLE_WRITE_ERROR ) {
                    status = Status::DiskError;
                } else {
                    status = Status::HttpError;
                }
            }
	    if (0 != fclose(fp) && Status::Success == status) {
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
                    (void) unlinkat(directoryFd, tempName.c_str(), 0);
                }
            }
        } else {
            LOGERR("Failed to open %s", fileName.c_str());
            status = Status::DiskError;
        }
    }

    return status;
}

size_t HttpClient::progressCb(void *ptr, double dltotal, double dlnow, double ultotal, double ulnow)
{
    HttpClient *pHttpClient = static_cast<HttpClient *>(ptr);

    // Validate dltotal is non-zero before division and divide first to avoid overflow
    if (dltotal > 0.0)
    {
        double ratio = dlnow / dltotal;
        // Clamp to [0.0, 1.0] (also makes NaN fall back to 0.0)
        if (!(ratio >= 0.0)) {
            ratio = 0.0;
        } else if (ratio > 1.0) {
            ratio = 1.0;
        }
        const int percent = static_cast<int>(ratio * 100.0);
        pHttpClient->progress = percent;
        // LOGTRACE("%d completed", percent);
    }
    else
    {
        pHttpClient->progress = 0;
    }

    return pHttpClient->bCancel;
}

size_t HttpClient::write_data(void *ptr, size_t size, size_t nmemb, FILE *stream) {
    // LOGTRACE("size=%ld nmemb=%ld", size, nmemb);
    return fwrite(ptr, size, nmemb, stream);
}

