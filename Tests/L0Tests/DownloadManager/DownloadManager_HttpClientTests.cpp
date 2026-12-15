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

/**
 * @file DownloadManager_HttpClientTests.cpp
 *
 * L0 tests for DownloadManagerHttpClient covering:
 *   - Construction initialises curl handle
 *   - Destruction cleans up without crash
 *   - downloadFile invalid URL returns HttpError
 *   - downloadFile unwritable destination returns DiskError
 *   - downloadFile 404 response returns HttpError (best-effort)
 *   - pause() does not crash
 *   - resume() does not crash
 *   - setRateLimit does not crash
 *   - getProgress returns 0 initially
 *   - getStatusCode returns 0 before any download
 */

#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <thread>
#include <core/core.h>

#include "DownloadManagerHttpClient.h"
#include "common/L0Expect.hpp"
#include "common/L0TestTypes.hpp"


// ─────────────────────────────────────────────────────────────────────────────
// Construction initialises curl handle (non-null)
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_HttpClient_ConstructionInitializesCurl()
{
    L0Test::TestResult tr;

    DownloadManagerHttpClient client;

    // We verify construction succeeded by checking observable initial state
    L0Test::ExpectEqU32(tr, static_cast<uint32_t>(client.getProgress()), 0u,
        "getProgress() returns 0 after construction (curl initialised)");
    L0Test::ExpectEqU32(tr, static_cast<uint32_t>(client.getStatusCode()), 0u,
        "getStatusCode() returns 0 after construction");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Destruction cleans up without crash
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_HttpClient_DestructionCleanupWithoutCrash()
{
    L0Test::TestResult tr;

    {
        DownloadManagerHttpClient client; // constructed
    } // destructor called here — must not crash

    L0Test::ExpectTrue(tr, true, "DownloadManagerHttpClient destructor does not crash");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// downloadFile with invalid URL returns HttpError
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_HttpClient_DownloadFileInvalidUrlReturnsHttpError()
{
    L0Test::TestResult tr;

    DownloadManagerHttpClient client;

    const std::string invalidUrl  = "not_a_valid_url";
    const std::string tmpFile     = "/tmp/dm_l0_invalid_url.out";
    (void) std::remove(tmpFile.c_str());

    const auto status = client.downloadFile(invalidUrl, tmpFile, 0u);

    L0Test::ExpectTrue(tr,
        status == DownloadManagerHttpClient::Status::HttpError,
        "downloadFile() with invalid URL returns HttpError");
    L0Test::ExpectTrue(tr, access(tmpFile.c_str(), F_OK) != 0,
        "downloadFile() rejects invalid URL before creating the destination");

    return tr.failures;
}

uint32_t Test_HttpClient_UrlSchemePolicy()
{
    L0Test::TestResult tr;

    L0Test::ExpectTrue(tr, DownloadManagerHttpClient::isSupportedUrl("http://example.invalid/file"), "HTTP URL is supported");
    L0Test::ExpectTrue(tr, DownloadManagerHttpClient::isSupportedUrl("HTTPS://example.invalid/file"), "URL scheme comparison is case-insensitive");
    L0Test::ExpectTrue(tr, !DownloadManagerHttpClient::isSupportedUrl("file:///tmp/input"), "Local file URL is rejected");
    L0Test::ExpectTrue(tr, !DownloadManagerHttpClient::isSupportedUrl("gopher://example.invalid/input"), "Unsupported network URL is rejected");
    L0Test::ExpectTrue(tr, !DownloadManagerHttpClient::isSupportedUrl(" http://example.invalid/file"), "Leading whitespace is rejected");
    L0Test::ExpectTrue(tr, !DownloadManagerHttpClient::isSupportedUrl("https%3a//example.invalid/file"), "Encoded scheme separator is rejected");
    L0Test::ExpectTrue(tr, !DownloadManagerHttpClient::isSupportedUrl("example.invalid/file"), "URL without scheme is rejected");

    return tr.failures;
}

uint32_t Test_HttpClient_DownloadFileRejectsSymlinkWithoutTargetSideEffect()
{
    L0Test::TestResult tr;
    DownloadManagerHttpClient client;

    char directoryTemplate[] = "/tmp/dm_symlink_XXXXXX";
    char* directory = mkdtemp(directoryTemplate);
    L0Test::ExpectTrue(tr, directory != nullptr, "Temporary test directory is created");
    if (directory == nullptr)
        return tr.failures;

    const std::string target = std::string(directory) + "/target";
    const std::string destination = std::string(directory) + "/download";
    FILE* targetFile = fopen(target.c_str(), "wb");
    L0Test::ExpectTrue(tr, targetFile != nullptr, "Symlink target is created");
    if (targetFile != nullptr) {
        fputs("unchanged", targetFile);
        fclose(targetFile);
    }
    L0Test::ExpectEqU32(tr, symlink(target.c_str(), destination.c_str()), 0, "Download destination symlink is created");

    const auto status = client.downloadFile("http://127.0.0.1:1/unreachable", destination, 0u);
    L0Test::ExpectEqU32(tr, static_cast<uint32_t>(status), static_cast<uint32_t>(DownloadManagerHttpClient::Status::DiskError), "Symlink destination is rejected");

    char content[16] = {};
    targetFile = fopen(target.c_str(), "rb");
    if (targetFile != nullptr) {
        fread(content, 1, sizeof(content) - 1, targetFile);
        fclose(targetFile);
    }
    L0Test::ExpectEqStr(tr, std::string(content), std::string("unchanged"), "Rejected download does not modify symlink target");
    struct stat destinationInfo;
    L0Test::ExpectTrue(tr, lstat(destination.c_str(), &destinationInfo) == 0 && S_ISLNK(destinationInfo.st_mode), "Rejected download does not replace the symlink");

    unlink(destination.c_str());
    unlink(target.c_str());
    rmdir(directory);
    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// downloadFile with unwritable destination returns DiskError
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_HttpClient_DownloadFileUnwritableDestReturnsDiskError()
{
    L0Test::TestResult tr;

    DownloadManagerHttpClient client;

    // Path under a non-existent directory → fopen fails → DiskError
    const std::string badPath = "/nonexistent_dir_dm_l0/file.pkg";
    const auto status = client.downloadFile("http://127.0.0.1:19999/unwritable_dest.pkg", badPath, 0u);

    L0Test::ExpectTrue(tr,
        status == DownloadManagerHttpClient::Status::DiskError,
        "downloadFile() with unwritable path returns DiskError");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// downloadFile 404 response is handled (best-effort without server)
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_HttpClient_DownloadFile404HandledGracefully()
{
    L0Test::TestResult tr;

    DownloadManagerHttpClient client;

    // NOTE: This test cannot exercise the httpCode==404 branch in downloadFile()
    // because that branch requires cc==CURLE_OK (a real HTTP response), which
    // needs a running HTTP server. A refused connection (127.0.0.1:19999) gives
    // CURLE_COULDNT_CONNECT → cc != CURLE_OK → reaches the else branch directly.
    // The 404-specific path is covered at integration level only.
    // This test verifies that an unreachable host returns a valid Status without crash.
    const std::string url = "http://127.0.0.1:19999/nonexistent_dm_l0_file.pkg";
    const std::string out = "/tmp/dm_l0_404_test.out";

    const auto status = client.downloadFile(url, out, 0u);

    L0Test::ExpectTrue(tr,
        DownloadManagerHttpClient::Status::HttpError == status,
        "downloadFile() with unreachable host returns HttpError");

    (void) std::remove(out.c_str());

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// pause() does not crash (calls curl_easy_pause on valid handle)
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_HttpClient_PauseDoesNotCrash()
{
    L0Test::TestResult tr;

    DownloadManagerHttpClient client;
    client.pause(); // must not crash even when not actively downloading

    L0Test::ExpectTrue(tr, true, "pause() does not crash outside of active download");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// resume() does not crash
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_HttpClient_ResumeDoesNotCrash()
{
    L0Test::TestResult tr;

    DownloadManagerHttpClient client;
    client.resume(); // must not crash

    L0Test::ExpectTrue(tr, true, "resume() does not crash outside of active download");

    return tr.failures;
}


// ─────────────────────────────────────────────────────────────────────────────
// setRateLimit does not crash
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_HttpClient_SetRateLimitDoesNotCrash()
{
    L0Test::TestResult tr;

    DownloadManagerHttpClient client;
    client.setRateLimit(1024u);   // apply a rate limit
    client.setRateLimit(0u);      // remove rate limit (unlimited)

    L0Test::ExpectTrue(tr, true, "setRateLimit() does not crash");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// getProgress returns 0 initially
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_HttpClient_GetProgressReturnsZeroInitially()
{
    L0Test::TestResult tr;

    DownloadManagerHttpClient client;
    L0Test::ExpectEqU32(tr, static_cast<uint32_t>(client.getProgress()), 0u,
        "getProgress() returns 0 before any download");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// getStatusCode returns 0 before any download
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_HttpClient_GetStatusCodeReturnsZeroInitially()
{
    L0Test::TestResult tr;

    DownloadManagerHttpClient client;
    L0Test::ExpectEqU32(tr, static_cast<uint32_t>(client.getStatusCode()), 0u,
        "getStatusCode() returns 0 before any download");

    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Unsupported file:// URL is rejected before transfer
// ─────────────────────────────────────────────────────────────────────────────

uint32_t Test_HttpClient_RejectsFileUrlReturnsHttpError()
{
    L0Test::TestResult tr;

    DownloadManagerHttpClient client;
    const auto status = client.downloadFile("file:///tmp/dm_l0_write_err_src.dat", "/dev/full", 0u);

    L0Test::ExpectTrue(tr,
        status == DownloadManagerHttpClient::Status::HttpError,
        "downloadFile() rejects file:// source URL with HttpError");
    return tr.failures;
}

// ─────────────────────────────────────────────────────────────────────────────
// Verify downloadFile() returns DiskError when downloaded data cannot be
// written to the destination
// ─────────────────────────────────────────────────────────────────────────────
uint32_t Test_HttpClient_WriteErrorCausesDiskError()
{
    L0Test::TestResult tr;

    const int serverFd = socket(AF_INET, SOCK_STREAM, 0);
    if (0 > serverFd)
    {
        L0Test::ExpectTrue(
            tr, false, "Failed to create local HTTP server socket");
        return tr.failures;
    }

    sockaddr_in serverAddress = {};
    serverAddress.sin_family = AF_INET;
    serverAddress.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    serverAddress.sin_port = htons(0);

    if (0 != bind(
            serverFd,
            reinterpret_cast<const sockaddr*>(&serverAddress),
            sizeof(serverAddress)))
    {
        close(serverFd);
        L0Test::ExpectTrue(
            tr, false, "Failed to bind local HTTP server socket");
        return tr.failures;
    }

    if (0 != listen(serverFd, 1))
    {
        close(serverFd);
        L0Test::ExpectTrue(
            tr, false, "Failed to listen on local HTTP server socket");
        return tr.failures;
    }

    socklen_t addressLength = sizeof(serverAddress);
    if (0 != getsockname(
            serverFd,
            reinterpret_cast<sockaddr*>(&serverAddress),
            &addressLength))
    {
        close(serverFd);
        L0Test::ExpectTrue(
            tr, false, "Failed to retrieve local HTTP server port");
        return tr.failures;
    }

    std::thread serverThread([serverFd] {
        const int connectionFd = accept(serverFd, nullptr, nullptr);

        if (0 <= connectionFd)
        {
            char request[1024] = {};
            (void)recv(connectionFd, request, sizeof(request), 0);

            static const char responseHeader[] =
                "HTTP/1.1 200 OK\r\n"
                "Content-Length: 65536\r\n"
                "Connection: close\r\n"
                "\r\n";

            static const char responseBody[64u * 1024u] = {};

            const auto sendAll =
                [connectionFd](const char* data, const size_t size) {
                    size_t totalSent = 0u;

                    while (totalSent < size)
                    {
                        const ssize_t sent = send(
                            connectionFd,
                            data + totalSent,
                            size - totalSent,
                            MSG_NOSIGNAL);

                        if (0 >= sent)
                        {
                            return false;
                        }

                        totalSent += static_cast<size_t>(sent);
                    }

                    return true;
                };

            if (sendAll(
                    responseHeader,
                    sizeof(responseHeader) - 1u))
            {
                (void)sendAll(responseBody, sizeof(responseBody));
            }

            close(connectionFd);
        }
    });

    const uint16_t port = ntohs(serverAddress.sin_port);
    const std::string url =
        "http://127.0.0.1:" + std::to_string(port) + "/write-error";

    DownloadManagerHttpClient client;
    const auto status = client.downloadFile(url, "/dev/full", 0u);

    serverThread.join();
    close(serverFd);

    L0Test::ExpectTrue(
        tr,
        DownloadManagerHttpClient::Status::DiskError == status,
        "downloadFile() maps CURLE_WRITE_ERROR to DiskError");

    return tr.failures;
}
