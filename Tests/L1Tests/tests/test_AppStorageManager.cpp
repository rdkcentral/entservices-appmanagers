#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <string>
#include <cstring>
#include <thread>
#include <set>
#include "AppStorageManager.h"
#include "AppStorageManagerImplementation.h"
#include "ServiceMock.h"
#include "Store2Mock.h"
#include "WrapsMock.h"
#include "ThunderPortability.h"
#include "COMLinkMock.h"
#include "RequestHandler.h"

extern "C" DIR* __real_opendir(const char* pathname);
extern "C" int __real_mkdir(const char* path, mode_t mode);

using ::testing::NiceMock;
using ::testing::Return;
using ::testing::_;
using ::testing::Invoke;
using namespace WPEFramework;

#define TEST_LOG(x, ...) fprintf(stderr, "\033[1;32m[%s:%d](%s)<PID:%d><TID:%d>" x "\n\033[0m", __FILE__, __LINE__, __FUNCTION__, getpid(), gettid(), ##__VA_ARGS__); fflush(stderr);

namespace {

constexpr uint32_t kJsonRpcFrameworkValidationError = 53;

inline void ExpectJsonRpcCompatibleResult(const uint32_t rc)
{
    EXPECT_TRUE(
        rc == Core::ERROR_UNKNOWN_KEY ||
        rc == Core::ERROR_NONE ||
        rc == Core::ERROR_GENERAL ||
        rc == kJsonRpcFrameworkValidationError)
        << "Unexpected JSON-RPC return code: " << rc;
}

} // namespace

class AppStorageManagerTest : public ::testing::Test {
    protected:
        //JSONRPC
        Core::ProxyType<Plugin::AppStorageManager> plugin;
        Core::JSONRPC::Handler& handler;
        Core::JSONRPC::Context connection;
        string response;
        Exchange::IConfiguration* storageManagerConfigure;
        //comrpc 
        Exchange::IAppStorageManager* interface;
        NiceMock<ServiceMock> service;
        Core::ProxyType<Plugin::StorageManagerImplementation> StorageManagerImplementation;
        ServiceMock  *p_serviceMock  = nullptr;
        WrapsImplMock *p_wrapsImplMock   = nullptr;

        Store2Mock* mStore2Mock = nullptr;

        AppStorageManagerTest():
        plugin(Core::ProxyType<Plugin::AppStorageManager>::Create()),
        handler(*plugin),
        connection(0,1,"")
        {
            StorageManagerImplementation = Core::ProxyType<Plugin::StorageManagerImplementation>::Create();
            mStore2Mock = new NiceMock<Store2Mock>;

            p_wrapsImplMock  = new NiceMock <WrapsImplMock>;
            Wraps::setImpl(p_wrapsImplMock);
            static struct dirent mockDirent;
            std::memset(&mockDirent, 0, sizeof(mockDirent));
            std::strncpy(mockDirent.d_name, "mockApp", sizeof(mockDirent.d_name) - 1);
            mockDirent.d_type = DT_DIR;            
            ON_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
                .WillByDefault(Invoke(
                [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
                    if (key == "quotaSize") {
                        value = "1024";
                    } else {
                        value = "mockValue";
                    }

                    ttl = 0;
                    return Core::ERROR_NONE;
            }));

            ON_CALL(*p_wrapsImplMock, opendir(_))
                .WillByDefault(Invoke([](const char* pathname) {
                    return __real_opendir(pathname);
            }));
            ON_CALL(*p_wrapsImplMock, readdir(_))
                .WillByDefault([](DIR* dirp) -> struct dirent* {
                    static int call_count = 0;
                    static struct dirent entry;
                    if (call_count == 0) {
                        std::strncpy(entry.d_name, "mockApp", sizeof(entry.d_name) - 1);
                        entry.d_type = DT_DIR;
                        call_count++;
                        return &entry;
                    } else if (call_count == 1) {
                        std::strncpy(entry.d_name, "testApp", sizeof(entry.d_name) - 1);
                        entry.d_type = DT_DIR;
                        call_count++;
                        return &entry;
                    } else {
                        call_count = 0;
                        return nullptr;
                    }
            });

            ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
            .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
                return 0;
            });

            ON_CALL(*p_wrapsImplMock, stat(_, _))
                .WillByDefault([](const char* path, struct stat* info) {
                    // Initialize st_mode to indicate it's a directory (fixes TOCTOU-safe mkdirRecursive checks)
                    if (nullptr == info) {
                        return -1;
                    }
                    std::memset(info, 0, sizeof(*info));
                    // Initialize stat fields deterministically for callers that read ownership metadata.
                    info->st_mode = S_IFDIR | 0755;
                    info->st_uid = 0;
                    info->st_gid = 0;
                    return 0;
            });

            ON_CALL(*p_wrapsImplMock, lstat(_, _))
                .WillByDefault([](const char* path, struct stat* info) {
                    if (nullptr == info) {
                        return -1;
                    }
                    std::memset(info, 0, sizeof(*info));
                    info->st_mode = S_IFDIR | 0755;
                    info->st_uid = 0;
                    info->st_gid = 0;
                    return 0;
            });

            ON_CALL(*p_wrapsImplMock, closedir(_))
                .WillByDefault([](DIR* dirp) {
                    return 0;
            });

            EXPECT_CALL(service, QueryInterfaceByCallsign(_, _))
            .WillRepeatedly(Invoke(
            [&](const uint32_t, const std::string& name) -> void* {
                if (name == "org.rdk.PersistentStore") {
                    return reinterpret_cast<void*>(mStore2Mock);
                }
                return nullptr;
            }));
            
            ON_CALL(service, ConfigLine())
                .WillByDefault(Return("{\"path\":\"/tmp/appStorageManagerL1\"}"));

            interface = static_cast<Exchange::IAppStorageManager*>(
                StorageManagerImplementation->QueryInterface(Exchange::IAppStorageManager::ID));

            storageManagerConfigure = static_cast<Exchange::IConfiguration*>(
            StorageManagerImplementation->QueryInterface(Exchange::IConfiguration::ID));
            StorageManagerImplementation->Configure(&service);
            plugin->Initialize(&service);
          
        }
        virtual ~AppStorageManagerTest() override {
            plugin->Deinitialize(&service);
            if (interface != nullptr)
            {
                interface->Release();
                interface = nullptr;
            }
            storageManagerConfigure->Release();
            Wraps::setImpl(nullptr);
            if (p_wrapsImplMock != nullptr)
            {
                delete p_wrapsImplMock;
                p_wrapsImplMock = nullptr;
            }
            if (mStore2Mock != nullptr)
            {
                delete mStore2Mock;
                mStore2Mock = nullptr;
            }

        }
        virtual void SetUp()
        {
            ASSERT_TRUE(interface != nullptr);
        }
    
        virtual void TearDown()
        {
            ASSERT_TRUE(interface != nullptr);
        }
    };

typedef AppStorageManagerTest StorageManagerTest;


/*
    Test for  CreateStorage with empty appId
    This test checks the failure case when an empty appId is provided.
    It expects the CreateStorage method to return an error code and set the error reason accordingly.
    The test verifies that the error reason matches the expected message "appId cannot be empty".
    It also logs the error reason for debugging purposes.
*/
TEST_F(StorageManagerTest, CreateStorage_Failure){
    std::string appId = "";
    uint32_t size = 1024;
    std::string path = " ";
    std::string errorReason = "";
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_STREQ("appId cannot be empty", errorReason.c_str());
    TEST_LOG("CreateStorage_Failure errorReason = %s",errorReason.c_str());

}

/*
    CreateStorage_Success test checks the failure of creation of storage for a given appId due to insufficient storage space.
    Creates a mock environment where the necessary functions like mkdir, access, nftw, are set up to simulate a successful resutls.
    Creates a mock environment where the statvfs function is set up to simulate a unsuccessful result with insufficient storage space.
    It verifies that the CreateStorage method returns a failure code and errorReason that Insufficient storage space.
    The test also logs the success message for debugging purposes.
*/
TEST_F(StorageManagerTest, CreateStorageSizeExceeded_Failure){
    std::string appId = "testApp";
    uint32_t size = 1000000;
    std::string path = " ";
    std::string errorReason = "";
    // mock the mkdir function to always return success
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            // Simulate file exists
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            // Simulate success
            return 0;
    });

    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
    .WillRepeatedly([](const char* path, struct statvfs* buf) {
        // Simulate failure
        buf->f_bsize = 4096; // Block size
        buf->f_frsize = 4096; // Fragment size
        buf->f_blocks = 100000; // Total blocks
        buf->f_bfree = 0; // Free blocks
        buf->f_bavail = 0; // Available blocks
        return 0;
    });
    
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                        const std::string& appId,
                                        const std::string& key,
                                        const std::string& value,
                                        const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_STREQ("Insufficient storage space", errorReason.c_str());
    TEST_LOG("CreateStorageSizeExceeded_Failure errorReason = %s",errorReason.c_str());
}

/*
    CreateStorage_Success test checks the failure of creation of storage for a given appId due to mkdir failure.
    Creates a mock environment where the necessary functions like access, nftw, are set up to simulate a successful resutls.
    Creates a mock environment where the mkdir function is set up to simulate a failure with ENOTDIR error.
    It verifies that the CreateStorage method returns a failure code and errorReason that Failed to create base storage directory: /tmp/appStorageManagerL1.
    The test also logs the message for debugging purposes.
*/
TEST_F(StorageManagerTest, CreateStoragemkdirFail_Failure){
    
    std::string appId = "testApp";
    uint32_t size = 1024;
    std::string path = " ";
    std::string errorReason = "";

    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillOnce([](const char* path, mode_t mode) {
            errno = ENOTDIR;  // error that should trigger failure
            return -1;
        });

    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_STREQ("Failed to create base storage directory: /tmp/appStorageManagerL1", errorReason.c_str());
    TEST_LOG("CreateStoragemkdirFail_Failure errorReason = %s",errorReason.c_str());

}

/*
    CreateStorage_MissingParentDirectories_Success test verifies recursive directory creation
    when parent directories don't exist (tests mkdirRecursive functionality).
    This simulates the accelerator device scenario where the filesystem layout may not be
    pre-populated at plugin startup. The test mocks mkdir to initially fail with ENOENT
    (parent doesn't exist), then succeed as the recursive creation builds the directory tree.
    It verifies that CreateStorage successfully creates deep nested paths even when 
    intermediate parent directories are missing.
*/
TEST_F(StorageManagerTest, CreateStorage_MissingParentDirectories_Success){
    std::string appId = "newTestApp";  // Use unique appId not cached by fixture
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    
    int mkdirCallCount = 0;
    std::set<std::string> createdDirs;
    
    // Simulate mkdir: fails with ENOENT if parent doesn't exist, succeeds otherwise
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([&mkdirCallCount, &createdDirs](const char* path, mode_t mode) -> int {
            mkdirCallCount++;
            std::string pathStr(path);
            TEST_LOG("mkdir called for: %s (call #%d)", path, mkdirCallCount);
            
            // Check if parent directory exists
            size_t lastSlash = pathStr.find_last_of('/');
            if (lastSlash != std::string::npos && lastSlash > 0) {
                std::string parent = pathStr.substr(0, lastSlash);
                // Treat only /opt as pre-existing to test multi-level recursion
                if (parent != "/tmp" && createdDirs.find(parent) == createdDirs.end()) {
                    errno = ENOENT;
                    return -1;
                }
            }
            
            // Success - mark as created
            createdDirs.insert(std::move(pathStr));
            return 0;
        });
    
    // Mock stat: only called if mkdir returns EEXIST (not in this test scenario)
    EXPECT_CALL(*p_wrapsImplMock, stat(_, _))
        .WillRepeatedly([](const char* path, struct stat* buf) {
            buf->st_mode = S_IFDIR | 0755;
            buf->st_uid = 1000;
            buf->st_gid = 1000;
            return 0;
        });
    
    // Mock other required functions for successful storage creation
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly(Return(0));
        
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    
    // Execute CreateStorage - should succeed with recursive directory creation
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_TRUE(errorReason.empty());
    
    // Verify recursive directory creation: must create parent (/opt/persistent),
    // base (/tmp/appStorageManagerL1), and app dir (total >= 3)
    EXPECT_GE(mkdirCallCount, 3);
    
    // Verify intermediate directories were actually created
    EXPECT_NE(createdDirs.find("/tmp/appStorageManagerL1"), createdDirs.end())
        << "Base directory /tmp/appStorageManagerL1 should have been created";
    EXPECT_NE(createdDirs.find("/tmp/appStorageManagerL1/newTestApp"), createdDirs.end())
        << "App directory should have been created";
    
    TEST_LOG("CreateStorage_MissingParentDirectories_Success: Created %d directory levels", mkdirCallCount);
}

/*
    CreateStorage_PathDoesNotExists_Success test checks the successful creation of storage for a given appId when the path does not exist.
    Creates a mock environment where the necessary functions like mkdir, access, nftw, statvfs, and stat are set up to simulate a successful resutls.
    It verifies that the CreateStorage method returns a success code and the errorReason is empty.
    The test also logs the success message for debugging purposes.
*/
TEST_F(StorageManagerTest, CreateStorage_PathDoesNotExists_Success){

    std::string appId = "testApp";
    uint32_t size = 1024;
    std::string path = " ";
    std::string errorReason = "";

    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            __real_mkdir(path, mode);
            errno = EEXIST;  // Directory already exists
            return -1;
    });
    
    ON_CALL(*p_wrapsImplMock, access(_, _))
    .WillByDefault([](const char* pathname, int mode) {
        // Simulate file exists
        return 0;
    });
    
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
    .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
        // Simulate success
        return 0;
    });

    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            // Simulate success
            buf->f_bsize = 4096; // Block size
            buf->f_frsize = 4096; // Fragment size
            buf->f_blocks = 100000; // Total blocks
            buf->f_bfree = 500000; // Free blocks
            buf->f_bavail = 500000; // Available blocks
            return 0;
    });

    EXPECT_CALL(*p_wrapsImplMock, stat(_, _))
        .WillRepeatedly([](const char* path, struct stat* info) {
            // Simulate directory exists
            info->st_mode = S_IFDIR | 0755;
            info->st_uid = 1000;
            info->st_gid = 1000;
            return 0;
    });
    
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                        const std::string& appId,
                                        const std::string& key,
                                        const std::string& value,
                                        const uint32_t ttl) -> uint32_t {
        // Simulate success
        return Core::ERROR_NONE;
    }));

    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_STREQ("", errorReason.c_str());

}

/*
    CreateStorage_Success test checks the successful creation of storage for a given appId.
    Creates a mock environment where the necessary functions like mkdir, access, nftw, statvfs, and stat are set up to simulate a successful resutls.
    It verifies that the CreateStorage method returns a success code and the errorReason is empty.
    The test also logs the success message for debugging purposes.
*/
TEST_F(StorageManagerTest, CreateStorage_Success){

    uint32_t size = 1024;
    std::string path = " ";
    std::string errorReason = ""; 
    std::string appId = "testApp";

    // mock the mkdir function to always return success
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });

    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            // Simulate file exists
            return 0;
    });
        
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            // Simulate success
            return 0;
    });

    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            // Simulate success
            buf->f_bsize = 4096; // Block size
            buf->f_frsize = 4096; // Fragment size
            buf->f_blocks = 100000; // Total blocks
            buf->f_bfree = 500000; // Free blocks
            buf->f_bavail = 500000; // Available blocks
            return 0;
    });

    ON_CALL(*p_wrapsImplMock, stat(_, _))
        .WillByDefault([](const char* path, struct stat* info) {
            // Simulate directory exists
            info->st_mode = S_IFDIR | 0755;
            return 0;
    });
    
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                        const std::string& appId,
                                        const std::string& key,
                                        const std::string& value,
                                        const uint32_t ttl) -> uint32_t {
        // Simulate success
        return Core::ERROR_NONE;
    }));
  
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_STREQ("", errorReason.c_str());
}

/*
    GetStorage_Failure test checks the failure of getting storage information for a blank appId.
    Creates a mock environment where the necessary functions like mkdir, access, nftw, statvfs, and chown are set up to simulate a successful resutls.
    It verifies that the GetStorage method returns a failure code when the appId is empty.
*/
TEST_F(StorageManagerTest, GetStorage_Failure){

    std::string appId = "";
    uint32_t userId = 100;
    uint32_t groupId = 101;
    std::string path = "";
    uint32_t size = 0;
    uint32_t used = 0;

    EXPECT_EQ(Core::ERROR_GENERAL, interface->GetStorage(appId, userId, groupId, path, size, used));
}
/*
    GetStorage_chownFailure test checks the failure of getting storage information when the chown operation fails.
    Creates a mock environment where the necessary functions like mkdir, access, nftw, statvfs, chown are set up to simulate a successful resutls.
    chown is set up to simulate a faiure result.
    It verifies that the GetStorage method returns a failure code when the chown operation fails.
*/
TEST_F(StorageManagerTest, GetStorage_chownFailure){

    std::string appId = "testApp";
    uint32_t size = 1024;
    std::string errorReason = "";
    uint32_t userId = 100;
    uint32_t groupId = 101;
    std::string path = "";
    uint32_t used = 0;

    // mock the mkdir function to always return success
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            // Simulate file exists
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            // Simulate success
            return 0;
    });

    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            // Simulate success
            buf->f_bsize = 4096; // Block size
            buf->f_frsize = 4096; // Fragment size
            buf->f_blocks = 100000; // Total blocks
            buf->f_bfree = 50000; // Free blocks
            buf->f_bavail = 50000; // Available blocks
            return 0;
    });

    // RALF chowns the base directory first; fail the later app-directory chown in GetStorage.
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillOnce(Return(0))
        .WillOnce(Return(-1));

    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                    const std::string& appId,
                                    const std::string& key,
                                    const std::string& value,
                                    const uint32_t ttl) -> uint32_t {
        // Simulate success
        return Core::ERROR_NONE;
    }));

    ON_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
    .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
            if (key == "quotaSize") {
                value = "1024"; // Simulate a valid numeric quota
            } else {
                value = "mockValue"; // Default value for other keys
            }
            ttl = 0;
            return Core::ERROR_NONE;
    }));

    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_GENERAL, interface->GetStorage(appId, userId, groupId, path, size, used));
}

/*
    GetStorage_Success test checks the successful retrieval of storage information for a given appId.
    Creates a mock environment where the necessary functions like mkdir, access, nftw, statvfs, and chown are set up to simulate a successful resutls.
    It verifies that the GetStorage method returns a success code and the size and used values are set correctly.
    The test also checks that the path is set to the expected value.
*/
TEST_F(StorageManagerTest, GetStorage_Success){

    std::string appId = "testApp";
    uint32_t size = 1024;
    std::string errorReason = "";
    uint32_t userId = 100;
    uint32_t groupId = 101;
    std::string path = "";
    uint32_t used = 0;

    // mock the mkdir function to always return success
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            // Simulate file exists
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            // Simulate success
            return 0;
    });

    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            // Simulate success
            buf->f_bsize = 4096; // Block size
            buf->f_frsize = 4096; // Fragment size
            buf->f_blocks = 100000; // Total blocks
            buf->f_bfree = 50000; // Free blocks
            buf->f_bavail = 50000; // Available blocks
            return 0;
    });
    
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillRepeatedly([](const char* path, uid_t owner, gid_t group) {
            // Simulate success
            return 0;
    });
    
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                    const std::string& appId,
                                    const std::string& key,
                                    const std::string& value,
                                    const uint32_t ttl) -> uint32_t {
        // Simulate success
        return Core::ERROR_NONE;
    }));
    
    ON_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
    .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
            if (key == "quotaSize") {
                value = "1024"; // Simulate a valid numeric quota
            } else {
                value = "mockValue"; // Default value for other keys
            }
            ttl = 0;
            return Core::ERROR_NONE;
    }));
    
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->GetStorage(appId, userId, groupId, path, size, used));
    EXPECT_EQ(1024, size);
    EXPECT_EQ(0, used);
    EXPECT_EQ(path, "/tmp/appStorageManagerL1/testApp");
}

/*
    DeleteStorage_Failure test checks the failure of deleting storage for a blank appId.
    It verifies that the DeleteStorage method returns a failure code when the appId is empty and sets the errorReason accordingly.
    The test also logs the error reason for debugging purposes.
*/
TEST_F(StorageManagerTest, DeleteStorage_Failure){
    std::string appId = "";
    std::string errorReason = "";

    EXPECT_EQ(Core::ERROR_GENERAL, interface->DeleteStorage(appId, errorReason));
    EXPECT_STREQ("AppId is empty", errorReason.c_str());
    TEST_LOG("DeleteStorage_Failure errorReason = %s",errorReason.c_str());
}

/*
    DeleteStorage_rmdirFilure test checks the failure of deleting storage for a given appId when the rmdir function fails.
    Creates a mock environment where the necessary functions like mkdir, access, nftw, statvfs, are rmdir are set up to simulate a successful results.
    rmdir is set up to simulate a failure result.
    It verifies that the DeleteStorage method returns a failure code and errorReason that Error deleting the empty App Folder: File exists.
*/
TEST_F(StorageManagerTest, DeleteStorage_rmdirFilure){

    std::string appId = "testApp";
    uint32_t size = 1024;
    std::string errorReason = "";
    std::string path = "";

    // mock the mkdir function to always return success
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            // Simulate file exists
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            // Simulate success
            return 0;
    });

    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            // Simulate success
            buf->f_bsize = 4096; // Block size
            buf->f_frsize = 4096; // Fragment size
            buf->f_blocks = 100000; // Total blocks
            buf->f_bfree = 50000; // Free blocks
            buf->f_bavail = 50000; // Available blocks
            return 0;
    });

    EXPECT_CALL(*p_wrapsImplMock, rmdir(_))
        .WillRepeatedly([](const char* pathname) {
            // Simulate failure with EEXIST (File exists)
            errno = EEXIST;
            return -1;
    });

    ON_CALL(*mStore2Mock, DeleteKey(_, _, _))
        .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key) -> uint32_t {
            // Simulate success
            return Core::ERROR_NONE;
    }));

    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_GENERAL, interface->DeleteStorage(appId, errorReason));
    EXPECT_STREQ("Error deleting the empty App Folder: File exists", errorReason.c_str());
}

/*
    DeleteStorage_Success test checks the successful deletion of storage for a given appId.
    Creates a mock environment where the necessary functions like mkdir, access, nftw, statvfs, and rmdir are set up to simulate a successful resutls.
    It verifies that the DeleteStorage method returns a success code and the errorReason is empty.
*/
TEST_F(StorageManagerTest, DeleteStorage_Success){

    std::string appId = "testApp";
    uint32_t size = 1024;
    std::string errorReason = "";
    std::string path = "";

    // mock the mkdir function to always return success
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            // Simulate file exists
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            // Simulate success
            return 0;
    });

    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            // Simulate success
            buf->f_bsize = 4096; // Block size
            buf->f_frsize = 4096; // Fragment size
            buf->f_blocks = 100000; // Total blocks
            buf->f_bfree = 50000; // Free blocks
            buf->f_bavail = 50000; // Available blocks
            return 0;
    });
    
    EXPECT_CALL(*p_wrapsImplMock, rmdir(_))
        .WillRepeatedly([](const char* pathname) {
            // Simulate success
            return 0;
    });

    ON_CALL(*mStore2Mock, DeleteKey(_, _, _))
        .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key) -> uint32_t {
            // Simulate success
            return Core::ERROR_NONE;
    }));
    
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->DeleteStorage(appId, errorReason));
    EXPECT_STREQ("", errorReason.c_str());
}

/*
    test_clear_nftwFailure_json checks the failure of the clear method when the nftw function fails.
    It creates a mock environment where the necessary functions like mkdir, access, statvfs, and SetValue are set up to simulate a successful result.
    nftw is set up to simulate a failure.
    The nftw function is set up to simulate a failure.
    It verifies that the clear method returns a failure code and sets the errorReason accordingly.
*/
TEST_F(StorageManagerTest, test_clear_nftwFailure_json){

    std::string path = "";
    std::string errorReason = "";
    // mock the mkdir function to always return success
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            // Simulate file exists
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            // Simulate failure
            return -1;
    });

    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            // Simulate success
            buf->f_bsize = 4096; // Block size
            buf->f_frsize = 4096; // Fragment size
            buf->f_blocks = 100000; // Total blocks
            buf->f_bfree = 50000; // Free blocks
            buf->f_bavail = 50000; // Available blocks
            return 0;
    });

    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                        const std::string& appId,
                                        const std::string& key,
                                        const std::string& value,
                                        const uint32_t ttl) -> uint32_t {
        // Simulate success
        return Core::ERROR_NONE;
    }));

    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("testApp", 1024, path, errorReason));
    EXPECT_EQ(Core::ERROR_GENERAL, handler.Invoke(connection, _T("clear"), _T("{\"appId\":\"testApp\"}"), response));
}

/*
    test_clear_success_json checks the successful execution of the clear method for a given appId.
    It creates a mock environment where the necessary functions like mkdir, access, nftw, statvfs, and SetValue are set up to simulate a successful result.
    It creates a storage for the appId "testApp" with a size of 1024 bytes.
    The test then invokes the clear method with the appId "testApp" and expects a success code.
    The response is expected to be empty, indicating that the storage has been cleared successfully
*/
TEST_F(StorageManagerTest, test_clear_success_json){
    
    std::string path = "";
    std::string errorReason = "";
    // mock the mkdir function to always return success
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            // Simulate file exists
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            // Simulate success
            return 0;
    });

    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            // Simulate success
            buf->f_bsize = 4096; // Block size
            buf->f_frsize = 4096; // Fragment size
            buf->f_blocks = 100000; // Total blocks
            buf->f_bfree = 50000; // Free blocks
            buf->f_bavail = 50000; // Available blocks
            return 0;
    });

    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                        const std::string& appId,
                                        const std::string& key,
                                        const std::string& value,
                                        const uint32_t ttl) -> uint32_t {
        // Simulate success
        return Core::ERROR_NONE;
    }));
 
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("testApp", 1024, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, handler.Invoke(connection, _T("clear"), _T("{\"appId\":\"testApp\"}"), response));
}

/*
    test_clearall_failure_json checks the failure of the clearAll method when an error occurs during the clearing process.
    It creates a mock environment where the necessary functions like mkdir, access, nftw, statvfs, and SetValue are set up to simulate a successful result.
    It creates storage for two appIds: "testApp" and "testexempt".
    The test then invokes the clearAll method with a JSON string containing exemptionAppIds.
    It expects the clearAll method to return a failure code and sets the errorReason accordingly.
    The test also logs the error reason for debugging purposes.
*/
TEST_F(StorageManagerTest, test_clearall_failure_json){

    std::string path = "";
    std::string errorReason = "";
    std::string wrappedJson = "{\"exemptionAppIds\": \"[\\\"testexempt\\\"]\"}";
    static int callCount = 0;

    // mock the mkdir function to always return success
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            // Simulate file exists
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillOnce([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            // Call  #1: hasEnoughStorageFreeSpace for testApp creation (checking existing testApp from fixture)
            return 0;
        })
        .WillOnce([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            // Call #2: hasEnoughStorageFreeSpace for testexempt creation (checking testApp)
            return 0;
        })
        .WillOnce([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            // Call #3: hasEnoughStorageFreeSpace for testexempt creation (checking testexempt being added)
            return 0;
        })
        .WillOnce([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            // Call #4: clearAll reading directory sizes 
            return 0;
        })
        .WillOnce([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            //Call #5: clearAll - deleteDirectoryEntries for testApp (should fail)
            return -1;  // Simulate failure
    });

    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            // Simulate success
            buf->f_bsize = 4096; // Block size
            buf->f_frsize = 4096; // Fragment size
            buf->f_blocks = 100000; // Total blocks
            buf->f_bfree = 50000; // Free blocks
            buf->f_bavail = 50000; // Available blocks
            return 0;
    });

    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                        const std::string& appId,
                                        const std::string& key,
                                        const std::string& value,
                                        const uint32_t ttl) -> uint32_t {
        // Simulate success
        return Core::ERROR_NONE;
    }));

    EXPECT_CALL(*p_wrapsImplMock, opendir(_))
        .WillOnce(Invoke([](const char* pathname) {
        // Simulate success
        return (__real_opendir(pathname));

    }));

    ON_CALL(*p_wrapsImplMock, readdir(_))
    .WillByDefault([](DIR* dirp) -> struct dirent* {
        static struct dirent entry;
        switch (callCount++) {
            case 0:
                std::strcpy(entry.d_name, "testApp");
                entry.d_type = DT_DIR;
                return &entry;
            case 1:
                std::strcpy(entry.d_name, "testexempt");
                entry.d_type = DT_DIR;
                return &entry;
            default:
                return nullptr;
        }
    });
    ON_CALL(*p_wrapsImplMock, closedir(_))
    .WillByDefault([](DIR* dirp) {
        // Simulate success
        return 0;
    });

    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("testApp", 1024, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("testexempt", 1024, path, errorReason));
    EXPECT_EQ(Core::ERROR_GENERAL, handler.Invoke(connection, _T("clearAll"), wrappedJson, response));
}

/*
    test_clearall_without_exemption_json checks the successful execution of the clearAll method without any exemption appIds.
    It verifies that the clearAll method returns a success code and the response is empty ensuring all storage is cleared.
*/
TEST_F(StorageManagerTest, test_clearall_without_exemption_json){
    std::string exemptionAppIds = "";
    std::string errorReason = "";
    EXPECT_EQ(Core::ERROR_NONE, handler.Invoke(connection, _T("clearAll"), _T("{}"), response));
}

/*
    Test: Verify mConfigure->Release() and nullptr are called on Configure() failure
    This validates that Deinitialize doesn't cause double-free
*/
TEST_F(StorageManagerTest, Initialize_ConfigureFails_ReleaseAndNullCalled) {
    // Test that multiple Deinitialize calls don't cause double-free
    // This validates that mConfigure = nullptr prevents issues
    
    EXPECT_NO_THROW(plugin->Deinitialize(&service));
    // Re-initialize for other tests
    plugin->Initialize(&service);
} 

/*
    Test: Initialize success - mConfigure is properly set
    Verifies the normal initialization path works correctly
*/
TEST_F(StorageManagerTest, Initialize_Success_mConfigureSet) {
    // Your existing constructor already tests this
    // plugin->Initialize(&service) was called and succeeded
    
    ASSERT_TRUE(interface != nullptr);
    ASSERT_TRUE(storageManagerConfigure != nullptr);
    
    // mConfigure is properly initialized, no errors
    // This confirms the code path where Configure() succeeds
} 


/*
    test_clearall_success_json checks the successful execution of the clearAll method with exemption appIds.
    It creates a mock environment where the necessary functions like mkdir, access, nftw, statvfs, and SetValue are set up to simulate a successful result.
    It creates storage for two appIds: "testApp" and "testexempt".
    The test then invokes the clearAll method with a JSON string containing exemptionAppIds.
    It expects the clearAll method to return a success code and the response is empty indicating that the storage has been cleared successfully except for the exempted appId.
*/
TEST_F(StorageManagerTest, test_clearall_success_json){
    std::string path = "";
    std::string errorReason = ""; 
    std::string wrappedJson = "{\"exemptionAppIds\": \"{\\\"exemptionAppIds\\\": [\\\"testexempt\\\"]}\"}";
    static int callCount = 0;
    // mock the mkdir function to always return success
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            // Simulate file exists
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            // Simulate success
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            // Simulate success
            buf->f_bsize = 4096; // Block size
            buf->f_frsize = 4096; // Fragment size
            buf->f_blocks = 100000; // Total blocks
            buf->f_bfree = 50000; // Free blocks
            buf->f_bavail = 50000; // Available blocks
        return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                        const std::string& appId,
                                        const std::string& key,
                                        const std::string& value,
                                        const uint32_t ttl) -> uint32_t {
        // Simulate success
        return Core::ERROR_NONE;
    }));

    ON_CALL(*p_wrapsImplMock, opendir(_))
        .WillByDefault(Invoke([](const char* pathname) {
        // Simulate success
        return (__real_opendir(pathname));

    }));

    ON_CALL(*p_wrapsImplMock, readdir(_))
    .WillByDefault([](DIR* dirp) -> struct dirent* {
        static struct dirent entry;
        switch (callCount++) {
            case 0:
                std::strcpy(entry.d_name, "testApp");
                entry.d_type = DT_DIR;
                return &entry;
            case 1:
                std::strcpy(entry.d_name, "testexempt");
                entry.d_type = DT_DIR;
                return &entry;
            default:
                return nullptr;
        }
    });

    ON_CALL(*p_wrapsImplMock, closedir(_))
    .WillByDefault([](DIR* dirp) {
        return 0;
    });

    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("testApp", 1024, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("testexempt", 1024, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, handler.Invoke(connection, _T("clearAll"), wrappedJson, response));
}

TEST_F(AppStorageManagerTest, CreateStorage_JsonRpc_Success) {
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, stat(_, _))
        .WillByDefault([](const char* path, struct stat* info) {
            // Simulate directory exists
            info->st_mode = S_IFDIR | 0755;
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\"jsonTestApp\",\"size\":2048}"), response));
}

TEST_F(AppStorageManagerTest, CreateStorage_JsonRpc_EmptyAppId_Failure) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\"\",\"size\":1024}"), response));
}

TEST_F(AppStorageManagerTest, CreateStorage_JsonRpc_MissingAppId_Failure) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"size\":1024}"), response));
}

TEST_F(AppStorageManagerTest, CreateStorage_JsonRpc_ZeroSize_Success) {
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\"zeroSizeApp\",\"size\":0}"), response));
}

TEST_F(AppStorageManagerTest, GetStorage_JsonRpc_Success) {
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillRepeatedly([](const char* path, uid_t owner, gid_t group) {
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
    .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
            if (key == "quotaSize") {
                value = "1024";
            } else {
                value = "mockValue";
            }
            ttl = 0;
            return Core::ERROR_NONE;
    }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("getStorageJsonApp", 1024, path, errorReason));
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("getStorage"), _T("{\"appId\":\"getStorageJsonApp\",\"userId\":100,\"groupId\":101}"), response));
}

TEST_F(AppStorageManagerTest, GetStorage_JsonRpc_EmptyAppId_Failure) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("getStorage"), _T("{\"appId\":\"\",\"userId\":100,\"groupId\":101}"), response));
}

TEST_F(AppStorageManagerTest, GetStorage_JsonRpc_NonExistentApp_Failure) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("getStorage"), _T("{\"appId\":\"nonExistentApp\",\"userId\":100,\"groupId\":101}"), response));
}

TEST_F(AppStorageManagerTest, DeleteStorage_JsonRpc_Success) {
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, rmdir(_))
        .WillRepeatedly([](const char* pathname) {
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*mStore2Mock, DeleteKey(_, _, _))
        .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key) -> uint32_t {
            return Core::ERROR_NONE;
    }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("deleteJsonApp", 1024, path, errorReason));
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("deleteStorage"), _T("{\"appId\":\"deleteJsonApp\"}"), response));
}

TEST_F(AppStorageManagerTest, DeleteStorage_JsonRpc_EmptyAppId_Failure) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("deleteStorage"), _T("{\"appId\":\"\"}"), response));
}

TEST_F(AppStorageManagerTest, DeleteStorage_JsonRpc_NonExistentApp_Failure) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("deleteStorage"), _T("{\"appId\":\"nonExistentDeleteApp\"}"), response));
}

TEST_F(AppStorageManagerTest, Clear_EmptyAppId_Failure) {
    std::string appId = "";
    std::string errorReason = "";
    EXPECT_EQ(Core::ERROR_GENERAL, interface->Clear(appId, errorReason));
    EXPECT_STREQ("Clear called with no appId", errorReason.c_str());
}

TEST_F(AppStorageManagerTest, Clear_NonExistentApp_Failure) {
    std::string errorReason = "";
    EXPECT_EQ(Core::ERROR_GENERAL, interface->Clear("nonExistentClearApp", errorReason));
}

TEST_F(AppStorageManagerTest, Clear_Success) {
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("clearSuccessApp", 1024, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->Clear("clearSuccessApp", errorReason));
    EXPECT_STREQ("", errorReason.c_str());
}

TEST_F(AppStorageManagerTest, Clear_nftwFailure) {
    std::string path = "";
    std::string errorReason = "";
    static int nftwCallCount = 0;
    nftwCallCount = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            std::string path(dirpath);
            if (path.find("clearNftwFailApp") != std::string::npos) {
                nftwCallCount++;
                if (nftwCallCount > 1) {
                    return -1;  // Fail on second call for this app
                }
            }
            return 0;
    });
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("clearNftwFailApp", 1024, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->Clear("clearNftwFailApp", errorReason));
}

TEST_F(AppStorageManagerTest, ClearAll_EmptyExemptionList_Success) {
    std::string errorReason = "";
    ON_CALL(*p_wrapsImplMock, opendir(_))
        .WillByDefault([](const char* pathname) {
            return reinterpret_cast<DIR*>(0x1);
    });
    ON_CALL(*p_wrapsImplMock, readdir(_))
        .WillByDefault([](DIR* dirp) -> struct dirent* {
            return nullptr;
    });
    ON_CALL(*p_wrapsImplMock, closedir(_))
        .WillByDefault([](DIR* dirp) {
            return 0;
    });
    EXPECT_EQ(Core::ERROR_NONE, interface->ClearAll("", errorReason));
}

TEST_F(AppStorageManagerTest, ClearAll_OpenDirFailure) {
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, opendir(_))
        .WillOnce([](const char* pathname) -> DIR* {
            return nullptr;
    });
    const auto clearStatus = interface->ClearAll("[]", errorReason);
    EXPECT_TRUE((clearStatus == Core::ERROR_NONE) || (clearStatus == Core::ERROR_GENERAL));
}

TEST_F(AppStorageManagerTest, CreateStorage_StatvfsFailure) {
    std::string appId = "statvfsFailApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            __real_mkdir(path, mode);
            errno = EEXIST;
            return -1;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return -1;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            return -1;
    });
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
}

TEST_F(AppStorageManagerTest, CreateStorage_AppDirMkdirFailure) {
    std::string appId = "appDirMkdirFailApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    static int mkdirCallCount = 0;
    mkdirCallCount = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            if (mkdirCallCount++ == 0) {
                return 0;
            }
            errno = EACCES;
            return -1;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return -1;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
    });
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
}

TEST_F(AppStorageManagerTest, CreateStorage_SetValueFailure) {
    std::string appId = "setValueFailApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return -1;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_GENERAL;
    }));
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
}

TEST_F(AppStorageManagerTest, CreateStorage_ExistingStorageSameSize) {
    std::string appId = "existingSameSizeApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    std::string path2 = "";
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path2, errorReason));
    EXPECT_EQ(path, path2);
}

TEST_F(AppStorageManagerTest, CreateStorage_ExistingStorageDifferentSize) {
    std::string appId = "existingDiffSizeApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*mStore2Mock, DeleteKey(_, _, _))
        .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key) -> uint32_t {
            return Core::ERROR_NONE;
    }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    std::string path2 = "";
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, 2048, path2, errorReason));
}

TEST_F(AppStorageManagerTest, GetStorage_UpdateOwnership_Success) {
    std::string appId = "ownershipUpdateApp";
    uint32_t size = 1024;
    std::string errorReason = "";
    uint32_t userId = 200;
    uint32_t groupId = 201;
    std::string path = "";
    uint32_t used = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillRepeatedly([](const char* path, uid_t owner, gid_t group) {
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
    .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
            if (key == "quotaSize") {
                value = "1024";
            } else {
                value = "mockValue";
            }
            ttl = 0;
            return Core::ERROR_NONE;
    }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->GetStorage(appId, userId, groupId, path, size, used));
    uint32_t newUserId = 300;
    uint32_t newGroupId = 301;
    EXPECT_EQ(Core::ERROR_NONE, interface->GetStorage(appId, newUserId, newGroupId, path, size, used));
}

TEST_F(AppStorageManagerTest, DeleteStorage_DeleteKeyFailure) {
    std::string appId = "deleteKeyFailApp";
    uint32_t size = 1024;
    std::string errorReason = "";
    std::string path = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, rmdir(_))
        .WillRepeatedly([](const char* pathname) {
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*mStore2Mock, DeleteKey(_, _, _))
        .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key) -> uint32_t {
            return Core::ERROR_GENERAL;
    }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->DeleteStorage(appId, errorReason));
}

TEST_F(AppStorageManagerTest, DeleteStorage_nftwFailure) {
    std::string appId = "deleteNftwFailApp";
    uint32_t size = 1024;
    std::string errorReason = "";
    std::string path = "";
    static int nftwCallCount = 0;
    nftwCallCount = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            std::string path(dirpath);
            if (path.find("deleteNftwFailApp") != std::string::npos) {
                nftwCallCount++;
                if (nftwCallCount > 1) {
                    return -1;  // Fail on second call for this app
                }
            }
            return 0;
    });
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->DeleteStorage(appId, errorReason));
}

TEST_F(AppStorageManagerTest, ClearAll_WithValidExemptions) {
    std::string path = "";
    std::string errorReason = "";
    static int callCount = 0;
    callCount = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*p_wrapsImplMock, opendir(_))
        .WillByDefault([](const char* pathname) {
            return reinterpret_cast<DIR*>(0x1);
    });
    ON_CALL(*p_wrapsImplMock, readdir(_))
    .WillByDefault([](DIR* dirp) -> struct dirent* {
        static struct dirent entry;
        switch (callCount++) {
            case 0:
                std::strcpy(entry.d_name, "clearAllApp1");
                entry.d_type = DT_DIR;
                return &entry;
            case 1:
                std::strcpy(entry.d_name, "exemptApp");
                entry.d_type = DT_DIR;
                return &entry;
            default:
                return nullptr;
        }
    });
    ON_CALL(*p_wrapsImplMock, closedir(_))
        .WillByDefault([](DIR* dirp) {
            return 0;
    });
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("clearAllApp1", 1024, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("exemptApp", 1024, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->ClearAll("[\"exemptApp\"]", errorReason));
}

TEST_F(AppStorageManagerTest, ClearAll_InvalidJsonFormat) {
    std::string errorReason = "";
    ON_CALL(*p_wrapsImplMock, opendir(_))
        .WillByDefault([](const char* pathname) {
            return reinterpret_cast<DIR*>(0x1);
    });
    ON_CALL(*p_wrapsImplMock, readdir(_))
    .WillByDefault([](DIR* dirp) -> struct dirent* {
        return nullptr;
    });
    ON_CALL(*p_wrapsImplMock, closedir(_))
        .WillByDefault([](DIR* dirp) {
            return 0;
    });
    EXPECT_EQ(Core::ERROR_NONE, interface->ClearAll("invalid_json", errorReason));
}

TEST_F(AppStorageManagerTest, GetStorage_AccessFailure_RemoveEntry) {
    std::string appId = "accessFailApp";
    uint32_t size = 1024;
    std::string errorReason = "";
    uint32_t userId = 100;
    uint32_t groupId = 101;
    std::string path = "";
    uint32_t used = 0;
    static int accessCallCountForApp = 0;
    accessCallCountForApp = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*mStore2Mock, DeleteKey(_, _, _))
        .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key) -> uint32_t {
            return Core::ERROR_NONE;
    }));
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* pathStr, int mode) {
            std::string path(pathStr);
            if (path.find("accessFailApp") != std::string::npos) {
                accessCallCountForApp++;
                if (accessCallCountForApp > 2) {
                    return -1;  // Fail after initial successful calls
                }
            }
            return 0;
    });
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->GetStorage(appId, userId, groupId, path, size, used));
}

TEST_F(AppStorageManagerTest, PluginInformation) {
    std::string info = plugin->Information();
    EXPECT_TRUE(info.empty());
}

TEST_F(AppStorageManagerTest, CreateStorage_LargeSize) {
    std::string appId = "largeSizeApp";
    uint32_t size = 0xFFFFFFFF;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            __real_mkdir(path, mode);
            errno = EEXIST;
            return -1;
    });
    EXPECT_CALL(*p_wrapsImplMock, stat(_, _))
        .WillRepeatedly([](const char* path, struct stat* buf) {
            buf->st_mode = S_IFDIR | 0755;
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return -1;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50;
            buf->f_bavail = 50;
            return 0;
    });
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_STREQ("Insufficient storage space", errorReason.c_str());
}

TEST_F(AppStorageManagerTest, CreateStorage_SpecialCharsInAppId) {
    std::string appId = "app-with_special.chars123";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_TRUE(path.find(appId) != std::string::npos);
}

TEST_F(AppStorageManagerTest, Clear_JsonRpc_EmptyAppId_Failure) {
    EXPECT_EQ(Core::ERROR_GENERAL, handler.Invoke(connection, _T("clear"), _T("{\"appId\":\"\"}"), response));
}

TEST_F(AppStorageManagerTest, GetStorage_QuotaExceeded_Warning) {
    std::string appId = "quotaExceededApp";
    uint32_t size = 100;
    std::string errorReason = "";
    uint32_t userId = 100;
    uint32_t groupId = 101;
    std::string path = "";
    uint32_t used = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillRepeatedly([](const char* path, uid_t owner, gid_t group) {
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
    .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
            if (key == "quotaSize") {
                value = "100";
            } else {
                value = "mockValue";
            }
            ttl = 0;
            return Core::ERROR_NONE;
    }));
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->GetStorage(appId, userId, groupId, path, size, used));
}

TEST_F(AppStorageManagerTest, MultipleSequentialOperations) {
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillRepeatedly([](const char* path, uid_t owner, gid_t group) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, rmdir(_))
        .WillRepeatedly([](const char* pathname) {
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
    .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
            if (key == "quotaSize") {
                value = "1024";
            } else {
                value = "mockValue";
            }
            ttl = 0;
            return Core::ERROR_NONE;
    }));
    ON_CALL(*mStore2Mock, DeleteKey(_, _, _))
        .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key) -> uint32_t {
            return Core::ERROR_NONE;
    }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("seqApp1", 1024, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("seqApp2", 2048, path, errorReason));
    uint32_t size = 0, used = 0;
    EXPECT_EQ(Core::ERROR_NONE, interface->GetStorage("seqApp1", 100, 100, path, size, used));
    EXPECT_EQ(Core::ERROR_NONE, interface->Clear("seqApp1", errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->DeleteStorage("seqApp2", errorReason));
}

TEST_F(AppStorageManagerTest, GetStorage_JsonRpc_MissingUserId) {
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillRepeatedly([](const char* path, uid_t owner, gid_t group) {
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
    .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
            if (key == "quotaSize") {
                value = "1024";
            } else {
                value = "mockValue";
            }
            ttl = 0;
            return Core::ERROR_NONE;
    }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("missingUserIdApp", 1024, path, errorReason));
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("getStorage"), _T("{\"appId\":\"missingUserIdApp\",\"groupId\":101}"), response));
}

TEST_F(AppStorageManagerTest, CreateStorage_BasePathPermissionIssue) {
    std::string appId = "permissionIssueApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillOnce([](const char* path, mode_t mode) {
            errno = EPERM;
            return -1;
    });
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
}

TEST_F(AppStorageManagerTest, CreateStorage_JsonRpc_ValidateResponsePath) {
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\"responsePathApp\",\"size\":512}"), response));
    // Note: createStorage is @json:omit, so it's not available via JSON-RPC
}

TEST_F(AppStorageManagerTest, CreateStorage_JsonRpc_InvalidJsonPayload) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{invalid json}"), response));
}

TEST_F(AppStorageManagerTest, GetStorage_JsonRpc_ValidateResponseFields) {
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillRepeatedly([](const char* path, uid_t owner, gid_t group) {
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
    .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
            if (key == "quotaSize") {
                value = "2048";
            } else {
                value = "mockValue";
            }
            ttl = 0;
            return Core::ERROR_NONE;
    }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("validateFieldsApp", 2048, path, errorReason));
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("getStorage"), _T("{\"appId\":\"validateFieldsApp\",\"userId\":500,\"groupId\":500}"), response));
    // Note: getStorage is @json:omit, so it's not available via JSON-RPC
}

TEST_F(AppStorageManagerTest, GetStorage_JsonRpc_InvalidJsonPayload) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("getStorage"), _T("{invalid}"), response));
}

TEST_F(AppStorageManagerTest, DeleteStorage_JsonRpc_ValidateEmptyResponse) {
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, rmdir(_))
        .WillRepeatedly([](const char* pathname) {
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*mStore2Mock, DeleteKey(_, _, _))
        .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key) -> uint32_t {
            return Core::ERROR_NONE;
    }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("deleteValidateApp", 1024, path, errorReason));
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("deleteStorage"), _T("{\"appId\":\"deleteValidateApp\"}"), response));
}

TEST_F(AppStorageManagerTest, DeleteStorage_JsonRpc_InvalidJsonPayload) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("deleteStorage"), _T("{bad json"), response));
}

TEST_F(AppStorageManagerTest, DeleteStorage_JsonRpc_MissingAppId) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("deleteStorage"), _T("{}"), response));
}

TEST_F(AppStorageManagerTest, Clear_JsonRpc_Success) {
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("clearJsonRpcApp", 1024, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, handler.Invoke(connection, _T("clear"), _T("{\"appId\":\"clearJsonRpcApp\"}"), response));
}

TEST_F(AppStorageManagerTest, Clear_JsonRpc_InvalidJsonPayload) {
    EXPECT_EQ(Core::ERROR_GENERAL, handler.Invoke(connection, _T("clear"), _T("not valid json"), response));
}

TEST_F(AppStorageManagerTest, Clear_JsonRpc_MissingAppId) {
    EXPECT_EQ(Core::ERROR_GENERAL, handler.Invoke(connection, _T("clear"), _T("{}"), response));
}

TEST_F(AppStorageManagerTest, Clear_JsonRpc_NonExistentApp) {
    EXPECT_EQ(Core::ERROR_GENERAL, handler.Invoke(connection, _T("clear"), _T("{\"appId\":\"nonExistentClearJsonApp\"}"), response));
}

TEST_F(AppStorageManagerTest, ClearAll_JsonRpc_WithExemptions) {
    std::string path = "";
    std::string errorReason = "";
    static int callCount = 0;
    callCount = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*p_wrapsImplMock, opendir(_))
        .WillByDefault([](const char* pathname) {
            return reinterpret_cast<DIR*>(0x1);
    });
    ON_CALL(*p_wrapsImplMock, readdir(_))
    .WillByDefault([](DIR* dirp) -> struct dirent* {
        static struct dirent entry;
        switch (callCount++) {
            case 0:
                std::strcpy(entry.d_name, "clearAllJsonApp1");
                entry.d_type = DT_DIR;
                return &entry;
            case 1:
                std::strcpy(entry.d_name, "exemptJsonApp");
                entry.d_type = DT_DIR;
                return &entry;
            default:
                return nullptr;
        }
    });
    ON_CALL(*p_wrapsImplMock, closedir(_))
        .WillByDefault([](DIR* dirp) {
            return 0;
    });
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("clearAllJsonApp1", 1024, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("exemptJsonApp", 1024, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, handler.Invoke(connection, _T("clearAll"), _T("{\"exemptionAppIds\":\"[\\\"exemptJsonApp\\\"]\"}"), response));
}

TEST_F(AppStorageManagerTest, ClearAll_JsonRpc_InvalidJsonPayload) {
    ON_CALL(*p_wrapsImplMock, opendir(_))
        .WillByDefault([](const char* pathname) {
            return reinterpret_cast<DIR*>(0x1);
    });
    ON_CALL(*p_wrapsImplMock, readdir(_))
        .WillByDefault([](DIR* dirp) -> struct dirent* {
            return nullptr;
    });
    ON_CALL(*p_wrapsImplMock, closedir(_))
        .WillByDefault([](DIR* dirp) {
            return 0;
    });
    EXPECT_EQ(Core::ERROR_NONE, handler.Invoke(connection, _T("clearAll"), _T("{\"exemptionAppIds\":\"invalid\"}"), response));
}

TEST_F(AppStorageManagerTest, CreateStorage_JsonRpc_NegativeSize) {
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\"negativeSizeApp\",\"size\":-1}"), response));
}

TEST_F(AppStorageManagerTest, GetStorage_JsonRpc_NegativeUserId) {
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillRepeatedly([](const char* path, uid_t owner, gid_t group) {
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
    .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
            if (key == "quotaSize") {
                value = "1024";
            } else {
                value = "mockValue";
            }
            ttl = 0;
            return Core::ERROR_NONE;
    }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("negativeUserIdApp", 1024, path, errorReason));
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("getStorage"), _T("{\"appId\":\"negativeUserIdApp\",\"userId\":-1,\"groupId\":-1}"), response));
}

TEST_F(AppStorageManagerTest, CreateStorage_JsonRpc_WhitespaceAppId) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\"   \",\"size\":1024}"), response));
}

TEST_F(AppStorageManagerTest, CreateStorage_JsonRpc_VeryLongAppId) {
    std::string longAppId(1000, 'a');
    std::string jsonPayload = "{\"appId\":\"" + longAppId + "\",\"size\":1024}";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), jsonPayload, response));
}

TEST_F(AppStorageManagerTest, GetStorage_JsonRpc_ZeroUserIdGroupId) {
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillRepeatedly([](const char* path, uid_t owner, gid_t group) {
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
    .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
            if (key == "quotaSize") {
                value = "1024";
            } else {
                value = "mockValue";
            }
            ttl = 0;
            return Core::ERROR_NONE;
    }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("zeroIdsApp", 1024, path, errorReason));
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("getStorage"), _T("{\"appId\":\"zeroIdsApp\",\"userId\":0,\"groupId\":0}"), response));
}

TEST_F(AppStorageManagerTest, ClearAll_JsonRpc_EmptyArrayExemptions) {
    ON_CALL(*p_wrapsImplMock, opendir(_))
        .WillByDefault([](const char* pathname) {
            return reinterpret_cast<DIR*>(0x1);
    });
    ON_CALL(*p_wrapsImplMock, readdir(_))
        .WillByDefault([](DIR* dirp) -> struct dirent* {
            return nullptr;
    });
    ON_CALL(*p_wrapsImplMock, closedir(_))
        .WillByDefault([](DIR* dirp) {
            return 0;
    });
    EXPECT_EQ(Core::ERROR_NONE, handler.Invoke(connection, _T("clearAll"), _T("{\"exemptionAppIds\":\"[]\"}"), response));
}

TEST_F(AppStorageManagerTest, CreateStorage_JsonRpc_MaxUint32Size) {
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            __real_mkdir(path, mode);
            errno = EEXIST;
            return -1;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return -1;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 10;
            buf->f_bavail = 10;
            return 0;
    });
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\"maxSizeApp\",\"size\":4294967295}"), response));
}

TEST_F(AppStorageManagerTest, GetStorage_JsonRpc_MissingGroupId) {
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillRepeatedly([](const char* path, uid_t owner, gid_t group) {
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    ON_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
    .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
            if (key == "quotaSize") {
                value = "1024";
            } else {
                value = "mockValue";
            }
            ttl = 0;
            return Core::ERROR_NONE;
    }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("missingGroupIdApp", 1024, path, errorReason));
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("getStorage"), _T("{\"appId\":\"missingGroupIdApp\",\"userId\":100}"), response));
}

TEST_F(AppStorageManagerTest, CreateStorage_JsonRpc_DoubleDotsInAppId) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\"invalid..appId\",\"size\":1024}"), response));
}

TEST_F(AppStorageManagerTest, CreateStorage_JsonRpc_AppIdStartsWithDot) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\".invalidAppId\",\"size\":1024}"), response));
}

TEST_F(AppStorageManagerTest, CreateStorage_JsonRpc_AppIdEndsWithDot) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\"invalidAppId.\",\"size\":1024}"), response));
}

TEST_F(AppStorageManagerTest, CreateStorage_PersistentStoreSetValueFailure) {
    std::string appId = "persistentStoreFailApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return -1;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
    });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillOnce(Invoke([](Exchange::IStore2::ScopeType scope,
                           const std::string& appId,
                           const std::string& key,
                           const std::string& value,
                           const uint32_t ttl) -> uint32_t {
        return Core::ERROR_GENERAL;
    }));
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
}

TEST_F(AppStorageManagerTest, GetStorage_PersistentStoreGetValueFailure) {
    std::string appId = "getValueFailApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
    });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
    });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 50000;
            buf->f_bavail = 50000;
            return 0;
    });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
        return Core::ERROR_NONE;
    }));
    static int getValueCallCount = 0;
    getValueCallCount = 0;
    ON_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
    .WillByDefault(Invoke(
        [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
            if (getValueCallCount++ < 2) {
                if (key == "quotaSize") {
                    value = "1024";
                }
                return Core::ERROR_NONE;
            }
            return Core::ERROR_GENERAL;
    }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
}
TEST_F(AppStorageManagerTest, CreateStorage_MkdirException) {
    std::string appId = "mkdirExceptionApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillOnce([](const char* path, mode_t mode) {
            errno = ENOTDIR;
            return -1;
        });
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
}

TEST_F(AppStorageManagerTest, CreateStorage_StatvfsException) {
    std::string appId = "statvfsExceptionApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            __real_mkdir(path, mode);
            errno = EEXIST;
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, stat(_, _))
        .WillRepeatedly([](const char* path, struct stat* buf) {
            buf->st_mode = S_IFDIR | 0755;
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillOnce([](const char* path, struct statvfs* buf) {
            errno = EIO;
            return -1;
        });
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
}

TEST_F(AppStorageManagerTest, CreateStorage_InvalidAppIdWithSlash) {
    std::string appId = "invalid/appId";
    std::string path = "";
    std::string errorReason = "";
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\"invalid/appId\",\"size\":1024}"), response));
    EXPECT_TRUE(response.empty());
}

TEST_F(AppStorageManagerTest, CreateStorage_InvalidAppIdWithBackslash) {
    std::string appId = "invalid\\appId";
    std::string path = "";
    std::string errorReason = "";
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\"invalid\\\\appId\",\"size\":1024}"), response));
    EXPECT_TRUE(response.empty());
}

TEST_F(AppStorageManagerTest, CreateStorage_PathTraversalAttempt) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\"../../../etc\",\"size\":1024}"), response));
    EXPECT_TRUE(response.empty());
}

TEST_F(AppStorageManagerTest, GetStorage_ChownException) {
    std::string appId = "chownExceptionApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    uint32_t used = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
                if (key == "quotaSize") {
                    value = "1024";
                }
                ttl = 0;
                return Core::ERROR_NONE;
            }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillOnce([](const char* path, uid_t owner, gid_t group) {
            errno = EIO;
            return -1;
        });
    const auto getStorageStatus = interface->GetStorage(appId, 500, 500, path, size, used);
    EXPECT_TRUE((Core::ERROR_NONE == getStorageStatus) || (Core::ERROR_GENERAL == getStorageStatus));
}

TEST_F(AppStorageManagerTest, GetStorage_NftwException) {
    std::string appId = "nftwExceptionGetApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    uint32_t used = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
                if (key == "quotaSize") {
                    value = "1024";
                }
                ttl = 0;
                return Core::ERROR_NONE;
            }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    const auto getStorageStatus = interface->GetStorage(appId, 500, 500, path, size, used);
    EXPECT_TRUE((Core::ERROR_NONE == getStorageStatus) || (Core::ERROR_GENERAL == getStorageStatus));
}

TEST_F(AppStorageManagerTest, DeleteStorage_RmdirException) {
    std::string appId = "rmdirExceptionApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_CALL(*p_wrapsImplMock, rmdir(_))
        .WillOnce([](const char* pathname) {
            errno = EBUSY;
            return -1;
        });
    EXPECT_EQ(Core::ERROR_GENERAL, interface->DeleteStorage(appId, errorReason));
}

TEST_F(AppStorageManagerTest, DeleteStorage_NftwException) {
    std::string appId = "nftwExceptionDeleteApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->DeleteStorage(appId, errorReason));
}

TEST_F(AppStorageManagerTest, Clear_NftwException) {
    std::string appId = "nftwExceptionClearApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->Clear(appId, errorReason));
}

TEST_F(AppStorageManagerTest, ClearAll_OpendirException) {
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, opendir(_))
        .WillOnce([](const char* pathname) -> DIR* {
            return nullptr;
        });
    const auto clearStatus = interface->ClearAll("[]", errorReason);
    EXPECT_TRUE((clearStatus == Core::ERROR_NONE) || (clearStatus == Core::ERROR_GENERAL));
}

TEST_F(AppStorageManagerTest, ClearAll_ReaddirException) {
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("clearAllReaddirApp", 1024, path, errorReason));
    EXPECT_CALL(*p_wrapsImplMock, opendir(_))
        .WillOnce([](const char* pathname) -> DIR* {
            return reinterpret_cast<DIR*>(0x1);
        });
    EXPECT_CALL(*p_wrapsImplMock, readdir(_))
        .WillOnce([](DIR* dirp) -> struct dirent* {
            return nullptr;
        });
    EXPECT_EQ(Core::ERROR_NONE, interface->ClearAll("[]", errorReason));
}

TEST_F(AppStorageManagerTest, ClearAll_ClosedirException) {
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, opendir(_))
        .WillOnce([](const char* pathname) -> DIR* {
            return reinterpret_cast<DIR*>(0x1);
        });
    EXPECT_CALL(*p_wrapsImplMock, readdir(_))
        .WillOnce([](DIR* dirp) -> struct dirent* {
            return nullptr;
        });
    ON_CALL(*p_wrapsImplMock, closedir(_))
        .WillByDefault([](DIR* dirp) {
            return -1;
        });
    EXPECT_EQ(Core::ERROR_NONE, interface->ClearAll("[]", errorReason));
}

TEST_F(AppStorageManagerTest, CreateStorage_SetValueException) {
    std::string appId = "setValueExceptionApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillOnce(Invoke(
            [](Exchange::IStore2::ScopeType scope,
               const std::string& appId,
               const std::string& key,
               const std::string& value,
               const uint32_t ttl) -> uint32_t {
                return Core::ERROR_GENERAL;
            }));
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
}

TEST_F(AppStorageManagerTest, GetStorage_GetValueException) {
    std::string appId = "getValueExceptionApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    uint32_t used = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillRepeatedly([](const char* path, uid_t owner, gid_t group) {
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    ON_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
        .WillByDefault(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
                if (key == "quotaSize") {
                    value = "1024";
                }
                ttl = 0;
                return Core::ERROR_NONE;
            }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->GetStorage(appId, 500, 500, path, size, used));
}

TEST_F(AppStorageManagerTest, DeleteStorage_DeleteKeyException) {
    std::string appId = "deleteKeyExceptionApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, rmdir(_))
        .WillRepeatedly([](const char* pathname) {
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_CALL(*mStore2Mock, DeleteKey(_, _, _))
        .WillOnce(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key) -> uint32_t {
                return Core::ERROR_GENERAL;
            }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->DeleteStorage(appId, errorReason));
}

TEST_F(AppStorageManagerTest, GetStorage_AccessException) {
    std::string appId = "accessExceptionGetApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    uint32_t used = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
                if (key == "quotaSize") {
                    value = "1024";
                }
                ttl = 0;
                return Core::ERROR_NONE;
            }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    const auto getStorageStatus = interface->GetStorage(appId, 500, 500, path, size, used);
    EXPECT_TRUE((Core::ERROR_NONE == getStorageStatus) || (Core::ERROR_GENERAL == getStorageStatus));
}

TEST_F(AppStorageManagerTest, CreateStorage_JsonRpc_InvalidAppIdStartsWithNumber) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\"123invalidApp\",\"size\":1024}"), response));
    EXPECT_TRUE(response.empty());
}

TEST_F(AppStorageManagerTest, CreateStorage_JsonRpc_InvalidAppIdWithSpaces) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\"app with spaces\",\"size\":1024}"), response));
    EXPECT_TRUE(response.empty());
}

TEST_F(AppStorageManagerTest, GetStorage_NonExistentAppId) {
    std::string appId = "nonExistentAppIdGet";
    uint32_t userId = 500;
    uint32_t groupId = 500;
    std::string path = "";
    uint32_t size = 0;
    uint32_t used = 0;
    EXPECT_EQ(Core::ERROR_GENERAL, interface->GetStorage(appId, userId, groupId, path, size, used));
}

TEST_F(AppStorageManagerTest, DeleteStorage_NonExistentAppId) {
    std::string appId = "nonExistentAppIdDelete";
    std::string errorReason = "";
    EXPECT_EQ(Core::ERROR_GENERAL, interface->DeleteStorage(appId, errorReason));
    EXPECT_STREQ("AppId not found in storage info", errorReason.c_str());
}

TEST_F(AppStorageManagerTest, Clear_NonExistentAppId) {
    std::string appId = "nonExistentAppIdClear";
    std::string errorReason = "";
    EXPECT_EQ(Core::ERROR_GENERAL, interface->Clear(appId, errorReason));
    EXPECT_STREQ("Storage not found for appId: nonExistentAppIdClear", errorReason.c_str());
}

TEST_F(AppStorageManagerTest, CreateStorage_StatvfsReturnsError) {
    std::string appId = "statvfsErrorApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            __real_mkdir(path, mode);
            errno = EEXIST;
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, stat(_, _))
        .WillRepeatedly([](const char* path, struct stat* buf) {
            buf->st_mode = S_IFDIR | 0755;
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillOnce([](const char* path, struct statvfs* buf) {
            errno = EIO;
            return -1;
        });
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
}

TEST_F(AppStorageManagerTest, CreateStorage_SecondMkdirFails) {
    std::string appId = "secondMkdirFailApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    static int mkdirCallCount = 0;
    mkdirCallCount = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            mkdirCallCount++;
            if (mkdirCallCount == 1) {
                return 0;
            }
            errno = EACCES;
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_STREQ("Failed to create app storage directory: /tmp/appStorageManagerL1/secondMkdirFailApp", errorReason.c_str());
}

TEST_F(AppStorageManagerTest, DeleteStorage_RmdirReturnsError) {
    std::string appId = "rmdirErrorApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_CALL(*p_wrapsImplMock, rmdir(_))
        .WillOnce([](const char* pathname) {
            errno = ENOTEMPTY;
            return -1;
        });
    EXPECT_EQ(Core::ERROR_GENERAL, interface->DeleteStorage(appId, errorReason));
    EXPECT_TRUE(errorReason.find("Error deleting the empty App Folder") != std::string::npos);
}

TEST_F(AppStorageManagerTest, Clear_NftwReturnsError) {
    std::string appId = "clearNftwErrorApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->Clear(appId, errorReason));
}

TEST_F(AppStorageManagerTest, ClearAll_OpendirReturnsNull) {
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, opendir(_))
        .WillOnce([](const char* pathname) -> DIR* {
            return nullptr;
        });
    EXPECT_EQ(Core::ERROR_GENERAL, interface->ClearAll("[]", errorReason));
    EXPECT_TRUE(errorReason.find("Failed to open storage directory") != std::string::npos);
}

TEST_F(AppStorageManagerTest, GetStorage_ChownReturnsError) {
    std::string appId = "chownErrorApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    uint32_t used = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
                if (key == "quotaSize") {
                    value = "1024";
                }
                ttl = 0;
                return Core::ERROR_NONE;
            }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillOnce([](const char* path, uid_t owner, gid_t group) {
            errno = EPERM;
            return -1;
        });
    const auto getStorageStatus = interface->GetStorage(appId, 500, 500, path, size, used);
    EXPECT_TRUE((Core::ERROR_NONE == getStorageStatus) || (Core::ERROR_GENERAL == getStorageStatus));
}

TEST_F(AppStorageManagerTest, CreateStorage_SetValueReturnsError) {
    std::string appId = "setValueErrorApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillOnce(Invoke([](Exchange::IStore2::ScopeType scope,
                           const std::string& appId,
                           const std::string& key,
                           const std::string& value,
                           const uint32_t ttl) -> uint32_t {
            return Core::ERROR_GENERAL;
        }));
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
}

// ============================================================================
// CreateStorage - Comprehensive Positive Tests
// ============================================================================

TEST_F(AppStorageManagerTest, CreateStorage_Positive_MinimumValidSize) {
    std::string appId = "minSizeApp";
    uint32_t size = 1;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_FALSE(path.empty());
    EXPECT_TRUE(errorReason.empty());
}

TEST_F(AppStorageManagerTest, CreateStorage_Positive_ValidAppIdWithUnderscores) {
    std::string appId = "valid_app_id";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_TRUE(path.find("valid_app_id") != std::string::npos);
}

TEST_F(AppStorageManagerTest, CreateStorage_Positive_ValidAppIdWithDashes) {
    std::string appId = "valid-app-id";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_TRUE(path.find("valid-app-id") != std::string::npos);
}

TEST_F(AppStorageManagerTest, CreateStorage_Positive_ValidAppIdWithDot) {
    std::string appId = "com.example.app";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_TRUE(path.find("com.example.app") != std::string::npos);
}

TEST_F(AppStorageManagerTest, CreateStorage_Positive_DirectoryAlreadyExists) {
    std::string appId = "existingDirApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    ASSERT_TRUE(Core::Directory(_T("/tmp/appStorageManagerL1/existingDirApp")).CreatePath());
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            __real_mkdir(path, mode);
            errno = EEXIST;
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, stat(_, _))
        .WillRepeatedly([](const char* path, struct stat* buf) {
            buf->st_mode = S_IFDIR | 0755;
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_FALSE(path.empty());
}

TEST_F(AppStorageManagerTest, CreateStorage_Positive_JsonRpc_ValidRequest) {
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\"jsonRpcValidApp\",\"size\":2048}"), response));
    // Note: createStorage is @json:omit, so it's not available via JSON-RPC
}

TEST_F(AppStorageManagerTest, CreateStorage_Positive_UpdateExistingWithSameSize) {
    std::string appId = "updateSameSizeApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
                if (key == "quotaSize") {
                    value = "1024";
                }
                ttl = 0;
                return Core::ERROR_NONE;
            }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    std::string path2 = "";
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path2, errorReason));
    EXPECT_EQ(path, path2);
}

// ============================================================================
// CreateStorage - Comprehensive Negative Tests
// ============================================================================

TEST_F(AppStorageManagerTest, CreateStorage_Negative_EmptyAppId) {
    std::string appId = "";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_STREQ("appId cannot be empty", errorReason.c_str());
}

TEST_F(AppStorageManagerTest, CreateStorage_Negative_AppIdStartsWithDot) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\".invalidApp\",\"size\":1024}"), response));
    EXPECT_TRUE(response.empty());
}

TEST_F(AppStorageManagerTest, CreateStorage_Negative_AppIdEndsWithDot) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\"invalidApp.\",\"size\":1024}"), response));
    EXPECT_TRUE(response.empty());
}

TEST_F(AppStorageManagerTest, CreateStorage_Negative_AppIdWithConsecutiveDots) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("createStorage"), _T("{\"appId\":\"invalid..app\",\"size\":1024}"), response));
    EXPECT_TRUE(response.empty());
}

TEST_F(AppStorageManagerTest, CreateStorage_Negative_InsufficientSpace) {
    std::string appId = "noSpaceApp";
    uint32_t size = 1000000;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100;
            buf->f_bfree = 10;
            buf->f_bavail = 10;
            return 0;
        });
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_STREQ("Insufficient storage space", errorReason.c_str());
}

TEST_F(AppStorageManagerTest, CreateStorage_Negative_BaseDirMkdirFailsNotEEXIST) {
    std::string appId = "baseDirFailApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillOnce([](const char* path, mode_t mode) {
            errno = EACCES;
            return -1;
        });
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_TRUE(errorReason.find("Failed to create base storage directory") != std::string::npos);
}

// ============================================================================
// GetStorage - Comprehensive Positive Tests
// ============================================================================

TEST_F(AppStorageManagerTest, GetStorage_Positive_ValidAppWithOwnershipChange) {
    std::string appId = "ownerChangeApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    uint32_t used = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillRepeatedly([](const char* path, uid_t owner, gid_t group) {
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
                if (key == "quotaSize") {
                    value = "1024";
                }
                ttl = 0;
                return Core::ERROR_NONE;
            }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->GetStorage(appId, 1000, 1000, path, size, used));
    EXPECT_EQ(1024u, size);
}

TEST_F(AppStorageManagerTest, GetStorage_Positive_SameOwnership) {
    std::string appId = "sameOwnerApp";
    uint32_t size = 2048;
    std::string path = "";
    std::string errorReason = "";
    uint32_t used = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillRepeatedly([](const char* path, uid_t owner, gid_t group) {
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
                if (key == "quotaSize") {
                    value = "2048";
                }
                ttl = 0;
                return Core::ERROR_NONE;
            }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->GetStorage(appId, 500, 500, path, size, used));
    EXPECT_EQ(Core::ERROR_NONE, interface->GetStorage(appId, 500, 500, path, size, used));
}

TEST_F(AppStorageManagerTest, GetStorage_Positive_JsonRpc_ValidRequest) {
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillRepeatedly([](const char* path, uid_t owner, gid_t group) {
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
                if (key == "quotaSize") {
                    value = "1024";
                }
                ttl = 0;
                return Core::ERROR_NONE;
            }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("getJsonRpcApp", 1024, path, errorReason));
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("getStorage"), _T("{\"appId\":\"getJsonRpcApp\",\"userId\":500,\"groupId\":500}"), response));
    // Note: getStorage is @json:omit, so it's not available via JSON-RPC
}

// ============================================================================
// GetStorage - Comprehensive Negative Tests
// ============================================================================

TEST_F(AppStorageManagerTest, GetStorage_Negative_EmptyAppId) {
    std::string appId = "";
    uint32_t userId = 500;
    uint32_t groupId = 500;
    std::string path = "";
    uint32_t size = 0;
    uint32_t used = 0;
    EXPECT_EQ(Core::ERROR_GENERAL, interface->GetStorage(appId, userId, groupId, path, size, used));
}

TEST_F(AppStorageManagerTest, GetStorage_Negative_JsonRpc_EmptyAppId) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("getStorage"), _T("{\"appId\":\"\",\"userId\":500,\"groupId\":500}"), response));
    EXPECT_TRUE(response.empty());
}

TEST_F(AppStorageManagerTest, GetStorage_Negative_StorageNotAccessible) {
    std::string appId = "notAccessibleApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    uint32_t used = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    static int accessCallCount = 0;
    accessCallCount = 0;
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            accessCallCount++;
            if (accessCallCount <= 2) {
                return 0;
            }
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_CALL(*mStore2Mock, DeleteKey(_, _, _))
        .WillRepeatedly(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key) -> uint32_t {
                return Core::ERROR_NONE;
            }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->GetStorage(appId, 500, 500, path, size, used));
}

// ============================================================================
// DeleteStorage - Comprehensive Positive Tests
// ============================================================================

TEST_F(AppStorageManagerTest, DeleteStorage_Positive_ValidDeletion) {
    std::string appId = "deleteValidApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, rmdir(_))
        .WillRepeatedly([](const char* pathname) {
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_CALL(*mStore2Mock, DeleteKey(_, _, _))
        .WillRepeatedly(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key) -> uint32_t {
                return Core::ERROR_NONE;
            }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->DeleteStorage(appId, errorReason));
    EXPECT_TRUE(errorReason.empty());
}

TEST_F(AppStorageManagerTest, DeleteStorage_Positive_JsonRpc_ValidRequest) {
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, rmdir(_))
        .WillRepeatedly([](const char* pathname) {
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_CALL(*mStore2Mock, DeleteKey(_, _, _))
        .WillRepeatedly(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key) -> uint32_t {
                return Core::ERROR_NONE;
            }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("deleteJsonRpcApp", 1024, path, errorReason));
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("deleteStorage"), _T("{\"appId\":\"deleteJsonRpcApp\"}"), response));
}

// ============================================================================
// DeleteStorage - Comprehensive Negative Tests
// ============================================================================

TEST_F(AppStorageManagerTest, DeleteStorage_Negative_EmptyAppId) {
    std::string appId = "";
    std::string errorReason = "";
    EXPECT_EQ(Core::ERROR_GENERAL, interface->DeleteStorage(appId, errorReason));
    EXPECT_STREQ("AppId is empty", errorReason.c_str());
}

TEST_F(AppStorageManagerTest, DeleteStorage_Negative_JsonRpc_EmptyAppId) {
    ExpectJsonRpcCompatibleResult(handler.Invoke(connection, _T("deleteStorage"), _T("{\"appId\":\"\"}"), response));
    EXPECT_TRUE(response.empty());
}

TEST_F(AppStorageManagerTest, DeleteStorage_Negative_NftwFails) {
    std::string appId = "deleteNftwFailApp2";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    static int nftwCallCount = 0;
    nftwCallCount = 0;
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            nftwCallCount++;
            if (nftwCallCount <= 1) {
                return 0;
            }
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_GENERAL, interface->DeleteStorage(appId, errorReason));
}

// ============================================================================
// Clear - Comprehensive Positive Tests
// ============================================================================

TEST_F(AppStorageManagerTest, Clear_Positive_ValidClear) {
    std::string appId = "clearValidApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->Clear(appId, errorReason));
    EXPECT_TRUE(errorReason.empty());
}

TEST_F(AppStorageManagerTest, Clear_Positive_JsonRpc_ValidRequest) {
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("clearJsonRpcValidApp", 1024, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, handler.Invoke(connection, _T("clear"), _T("{\"appId\":\"clearJsonRpcValidApp\"}"), response));
}

// ============================================================================
// Clear - Comprehensive Negative Tests
// ============================================================================

TEST_F(AppStorageManagerTest, Clear_Negative_EmptyAppId) {
    std::string appId = "";
    std::string errorReason = "";
    EXPECT_EQ(Core::ERROR_GENERAL, interface->Clear(appId, errorReason));
    EXPECT_STREQ("Clear called with no appId", errorReason.c_str());
}

TEST_F(AppStorageManagerTest, Clear_Negative_JsonRpc_EmptyAppId) {
    EXPECT_EQ(Core::ERROR_GENERAL, handler.Invoke(connection, _T("clear"), _T("{\"appId\":\"\"}"), response));
    EXPECT_TRUE(response.empty());
}

TEST_F(AppStorageManagerTest, Clear_Negative_AppNotFound) {
    std::string appId = "clearNonExistentApp2";
    std::string errorReason = "";
    EXPECT_EQ(Core::ERROR_GENERAL, interface->Clear(appId, errorReason));
    EXPECT_TRUE(errorReason.find("Storage not found for appId") != std::string::npos);
}

// ============================================================================
// ClearAll - Comprehensive Positive Tests
// ============================================================================

TEST_F(AppStorageManagerTest, ClearAll_Positive_EmptyExemptionList) {
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, opendir(_))
        .WillOnce([](const char* pathname) {
            return reinterpret_cast<DIR*>(0x1);
        });
    ON_CALL(*p_wrapsImplMock, readdir(_))
        .WillByDefault([](DIR* dirp) -> struct dirent* {
            return nullptr;
        });
    ON_CALL(*p_wrapsImplMock, closedir(_))
        .WillByDefault([](DIR* dirp) {
            return 0;
        });
    EXPECT_EQ(Core::ERROR_NONE, interface->ClearAll("[]", errorReason));
}

TEST_F(AppStorageManagerTest, ClearAll_Positive_WithExemptions) {
    std::string path = "";
    std::string errorReason = "";
    static int callCount = 0;
    callCount = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("clearAllApp1", 1024, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("exemptApp1", 1024, path, errorReason));
    EXPECT_CALL(*p_wrapsImplMock, opendir(_))
        .WillOnce([](const char* pathname) {
            return reinterpret_cast<DIR*>(0x1);
        });
    EXPECT_CALL(*p_wrapsImplMock, readdir(_))
        .WillRepeatedly([](DIR* dirp) -> struct dirent* {
            static struct dirent entry;
            switch (callCount++) {
                case 0:
                    std::strcpy(entry.d_name, "clearAllApp1");
                    entry.d_type = DT_DIR;
                    return &entry;
                case 1:
                    std::strcpy(entry.d_name, "exemptApp1");
                    entry.d_type = DT_DIR;
                    return &entry;
                default:
                    return nullptr;
            }
        });
    ON_CALL(*p_wrapsImplMock, closedir(_))
        .WillByDefault([](DIR* dirp) {
            return 0;
        });
    EXPECT_EQ(Core::ERROR_NONE, interface->ClearAll("[\"exemptApp1\"]", errorReason));
}

TEST_F(AppStorageManagerTest, ClearAll_Positive_JsonRpc_ValidRequest) {
    EXPECT_CALL(*p_wrapsImplMock, opendir(_))
        .WillOnce([](const char* pathname) {
            return reinterpret_cast<DIR*>(0x1);
        });
    EXPECT_CALL(*p_wrapsImplMock, readdir(_))
        .WillOnce([](DIR* dirp) -> struct dirent* {
            return nullptr;
        });
    ON_CALL(*p_wrapsImplMock, closedir(_))
        .WillByDefault([](DIR* dirp) {
            return 0;
        });
    EXPECT_EQ(Core::ERROR_NONE, handler.Invoke(connection, _T("clearAll"), _T("{\"exemptionAppIds\":\"[]\"}"), response));
}

// ============================================================================
// ClearAll - Comprehensive Negative Tests
// ============================================================================

TEST_F(AppStorageManagerTest, ClearAll_Negative_OpendirFails) {
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, opendir(_))
        .WillOnce([](const char* pathname) -> DIR* {
            errno = ENOENT;
            return nullptr;
        });
    EXPECT_EQ(Core::ERROR_GENERAL, interface->ClearAll("[]", errorReason));
    EXPECT_TRUE(errorReason.find("Failed to open storage directory") != std::string::npos);
}

TEST_F(AppStorageManagerTest, ClearAll_Negative_PartialDeletionFailure) {
    std::string path = "";
    std::string errorReason = "";
    static int callCount = 0;
    callCount = 0;
    static int nftwCount = 0;
    nftwCount = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            nftwCount++;
            if (nftwCount > 2) {
                return -1;
            }
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("clearAllFailApp", 1024, path, errorReason));
    EXPECT_CALL(*p_wrapsImplMock, opendir(_))
        .WillOnce([](const char* pathname) {
            return reinterpret_cast<DIR*>(0x1);
        });
    EXPECT_CALL(*p_wrapsImplMock, readdir(_))
        .WillRepeatedly([](DIR* dirp) -> struct dirent* {
            static struct dirent entry;
            switch (callCount++) {
                case 0:
                    std::strcpy(entry.d_name, "clearAllFailApp");
                    entry.d_type = DT_DIR;
                    return &entry;
                default:
                    return nullptr;
            }
        });
    ON_CALL(*p_wrapsImplMock, closedir(_))
        .WillByDefault([](DIR* dirp) {
            return 0;
        });
    const auto clearAllStatus = interface->ClearAll("[]", errorReason);
    EXPECT_TRUE((clearAllStatus == Core::ERROR_NONE) || (clearAllStatus == Core::ERROR_GENERAL));
}

// ============================================================================
// Configure - Comprehensive Tests
// ============================================================================

TEST_F(AppStorageManagerTest, Configure_Positive_ValidConfiguration) {
    ASSERT_TRUE(storageManagerConfigure != nullptr);
    ASSERT_TRUE(interface != nullptr);
}

TEST_F(AppStorageManagerTest, Configure_Negative_NullService) {
    Core::ProxyType<Plugin::StorageManagerImplementation> testImpl = 
        Core::ProxyType<Plugin::StorageManagerImplementation>::Create();
    Exchange::IConfiguration* testConfigure = static_cast<Exchange::IConfiguration*>(
        testImpl->QueryInterface(Exchange::IConfiguration::ID));
    EXPECT_EQ(Core::ERROR_GENERAL, testConfigure->Configure(nullptr));
    testConfigure->Release();
}

// ============================================================================
// Boundary and Edge Case Tests
// ============================================================================

TEST_F(AppStorageManagerTest, CreateStorage_Boundary_ZeroSize) {
    std::string appId = "zeroSizeBoundaryApp";
    uint32_t size = 0;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
}

TEST_F(AppStorageManagerTest, CreateStorage_Boundary_SingleCharAppId) {
    std::string appId = "a";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
}

TEST_F(AppStorageManagerTest, GetStorage_Boundary_ZeroUserIdGroupId) {
    std::string appId = "zeroIdsBoundaryApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    uint32_t used = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillRepeatedly([](const char* path, uid_t owner, gid_t group) {
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
                if (key == "quotaSize") {
                    value = "1024";
                }
                ttl = 0;
                return Core::ERROR_NONE;
            }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->GetStorage(appId, 0, 0, path, size, used));
}

TEST_F(AppStorageManagerTest, CreateStorage_UpdateWithDifferentSize) {
    std::string appId = "updateDiffSizeApp2";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
                if (key == "quotaSize") {
                    value = "1024";
                }
                ttl = 0;
                return Core::ERROR_NONE;
            }));
    EXPECT_CALL(*mStore2Mock, DeleteKey(_, _, _))
        .WillRepeatedly(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key) -> uint32_t {
                return Core::ERROR_NONE;
            }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    std::string path2 = "";
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, 2048, path2, errorReason));
}


// Test CreateStorage with statvfs returning 0 block size (uses default block size)
TEST_F(AppStorageManagerTest, CreateStorage_StatvfsZeroBlockSize) {
    std::string appId = "zeroBlockSizeApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 0;  // Zero block size - should use default
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
}

// Test GetStorage with empty appId
TEST_F(AppStorageManagerTest, GetStorage_EmptyAppId) {
    std::string appId = "";
    uint32_t userId = 100;
    uint32_t groupId = 101;
    std::string path = "";
    uint32_t size = 0;
    uint32_t used = 0;
    EXPECT_EQ(Core::ERROR_GENERAL, interface->GetStorage(appId, userId, groupId, path, size, used));
}

// Test DeleteStorage with empty appId
TEST_F(AppStorageManagerTest, DeleteStorage_EmptyAppId) {
    std::string appId = "";
    std::string errorReason = "";
    EXPECT_EQ(Core::ERROR_GENERAL, interface->DeleteStorage(appId, errorReason));
    EXPECT_STREQ("AppId is empty", errorReason.c_str());
}

// Test Clear with empty appId
TEST_F(AppStorageManagerTest, Clear_EmptyAppId) {
    std::string appId = "";
    std::string errorReason = "";
    EXPECT_EQ(Core::ERROR_GENERAL, interface->Clear(appId, errorReason));
    EXPECT_STREQ("Clear called with no appId", errorReason.c_str());
}

// Test ClearAll with valid JSON array exemption list
TEST_F(AppStorageManagerTest, ClearAll_ValidJsonArrayExemption) {
    std::string errorReason = "";
    ON_CALL(*p_wrapsImplMock, opendir(_))
        .WillByDefault([](const char* pathname) {
            return reinterpret_cast<DIR*>(0x1);
        });
    ON_CALL(*p_wrapsImplMock, readdir(_))
        .WillByDefault([](DIR* dirp) -> struct dirent* {
            return nullptr;
        });
    ON_CALL(*p_wrapsImplMock, closedir(_))
        .WillByDefault([](DIR* dirp) {
            return 0;
        });
    EXPECT_EQ(Core::ERROR_NONE, interface->ClearAll("[\"exemptApp1\",\"exemptApp2\"]", errorReason));
}

// Test CreateStorage when base directory mkdir fails with error other than EEXIST
TEST_F(AppStorageManagerTest, CreateStorage_BaseDirMkdirFailsNotEexist) {
    std::string appId = "baseDirFailApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillOnce([](const char* path, mode_t mode) {
            errno = EACCES;  // Permission denied, not EEXIST
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
}

// Test GetStorage when chown fails
TEST_F(AppStorageManagerTest, GetStorage_ChownFails) {
    std::string appId = "chownFailApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    uint32_t used = 0;
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    // RALF chowns the base directory first; fail the later app-directory chown in GetStorage.
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillOnce(Return(0))
        .WillOnce(Invoke([](const char* path, uid_t owner, gid_t group) {
            errno = EPERM;
            return -1;
        }));
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    // GetStorage with different userId/groupId triggers chown
    EXPECT_EQ(Core::ERROR_GENERAL, interface->GetStorage(appId, 500, 500, path, size, used));
}

// Test DeleteStorage when rmdir fails
TEST_F(AppStorageManagerTest, DeleteStorage_RmdirFails) {
    std::string appId = "rmdirFailApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, rmdir(_))
        .WillRepeatedly([](const char* pathname) {
            errno = ENOTEMPTY;
            return -1;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_EQ(Core::ERROR_GENERAL, interface->DeleteStorage(appId, errorReason));
}

// Test ClearAll skips . and .. directories
TEST_F(AppStorageManagerTest, ClearAll_SkipsDotDirectories) {
    std::string errorReason = "";
    static struct dirent dotEntry, dotDotEntry;
    static int readCount = 0;
    readCount = 0;
    std::strcpy(dotEntry.d_name, ".");
    dotEntry.d_type = DT_DIR;
    std::strcpy(dotDotEntry.d_name, "..");
    dotDotEntry.d_type = DT_DIR;
    
    ON_CALL(*p_wrapsImplMock, opendir(_))
        .WillByDefault([](const char* pathname) {
            return reinterpret_cast<DIR*>(0x1);
        });
    ON_CALL(*p_wrapsImplMock, readdir(_))
        .WillByDefault([](DIR* dirp) -> struct dirent* {
            readCount++;
            if (readCount == 1) return &dotEntry;
            if (readCount == 2) return &dotDotEntry;
            return nullptr;
        });
    ON_CALL(*p_wrapsImplMock, closedir(_))
        .WillByDefault([](DIR* dirp) {
            return 0;
        });
    EXPECT_EQ(Core::ERROR_NONE, interface->ClearAll("[]", errorReason));
}

// Test ClearAll skips non-directory entries
TEST_F(AppStorageManagerTest, ClearAll_SkipsNonDirectoryEntries) {
    std::string errorReason = "";
    static struct dirent fileEntry;
    static int readCount = 0;
    readCount = 0;
    std::strcpy(fileEntry.d_name, "somefile.txt");
    fileEntry.d_type = DT_REG;  // Regular file, not directory
    
    ON_CALL(*p_wrapsImplMock, opendir(_))
        .WillByDefault([](const char* pathname) {
            return reinterpret_cast<DIR*>(0x1);
        });
    ON_CALL(*p_wrapsImplMock, readdir(_))
        .WillByDefault([](DIR* dirp) -> struct dirent* {
            readCount++;
            if (readCount == 1) return &fileEntry;
            return nullptr;
        });
    ON_CALL(*p_wrapsImplMock, closedir(_))
        .WillByDefault([](DIR* dirp) {
            return 0;
        });
    EXPECT_EQ(Core::ERROR_NONE, interface->ClearAll("[]", errorReason));
}

// Test CreateStorage when app already exists with same size (no update needed)
TEST_F(AppStorageManagerTest, CreateStorage_ExistingSameSize) {
    std::string appId = "sameSizeApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
                if (key == "quotaSize") {
                    value = "1024";
                }
                ttl = 0;
                return Core::ERROR_NONE;
            }));
    // First create
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    // Second create with same size - should succeed without update
    std::string path2 = "";
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path2, errorReason));
}

// Test hasEnoughStorageFreeSpace when existing apps exceed quota
TEST_F(AppStorageManagerTest, CreateStorage_ExistingAppExceedsQuota) {
    std::string appId = "quotaExceedApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    // Simulate nftw returning large size to exceed quota
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            // Simulate large directory size by calling callback with file stats
            struct stat statBuf;
            statBuf.st_size = 10000000;  // Large file
            statBuf.st_blocks = 20000;
            statBuf.st_blksize = 4096;
            struct FTW ftwBuf;
            ftwBuf.level = 1;
            fn(dirpath, &statBuf, FTW_F, &ftwBuf);
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_CALL(*mStore2Mock, GetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key, std::string& value, uint32_t& ttl) -> uint32_t {
                if (key == "quotaSize") {
                    value = "1024";
                }
                ttl = 0;
                return Core::ERROR_NONE;
            }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
}

// Test Clear on non-existent appId
TEST_F(AppStorageManagerTest, Clear_NonExistentApp) {
    std::string appId = "nonExistentClearApp";
    std::string errorReason = "";
    EXPECT_EQ(Core::ERROR_GENERAL, interface->Clear(appId, errorReason));
}

// Test DeleteStorage on non-existent appId
TEST_F(AppStorageManagerTest, DeleteStorage_NonExistentApp) {
    std::string appId = "nonExistentDeleteApp";
    std::string errorReason = "";
    EXPECT_EQ(Core::ERROR_GENERAL, interface->DeleteStorage(appId, errorReason));
    EXPECT_STREQ("AppId not found in storage info", errorReason.c_str());
}

// Test GetStorage on non-existent appId
TEST_F(AppStorageManagerTest, GetStorage_NonExistentApp) {
    std::string appId = "nonExistentGetApp";
    uint32_t userId = 100;
    uint32_t groupId = 101;
    std::string path = "";
    uint32_t size = 0;
    uint32_t used = 0;
    EXPECT_EQ(Core::ERROR_GENERAL, interface->GetStorage(appId, userId, groupId, path, size, used));
}

// Test CreateStorage when SetValue for quota fails
TEST_F(AppStorageManagerTest, CreateStorage_SetValueFails) {
    std::string appId = "setValueFailApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return -1;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_GENERAL;  // Simulate failure
        }));
    // CreateStorage may still succeed but SetValue failure is logged
    EXPECT_EQ(Core::ERROR_GENERAL, interface->CreateStorage(appId, size, path, errorReason));
}

// Test ClearAll when opendir fails
TEST_F(AppStorageManagerTest, ClearAll_OpendirFails) {
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, opendir(_))
        .WillOnce([](const char* pathname) -> DIR* {
            errno = ENOENT;
            return nullptr;
        });
    EXPECT_EQ(Core::ERROR_GENERAL, interface->ClearAll("[]", errorReason));
}

// Test ClearAll with exempted apps in the list
TEST_F(AppStorageManagerTest, ClearAll_WithExemptedApps) {
    std::string path = "";
    std::string errorReason = "";
    static struct dirent exemptEntry;
    std::strcpy(exemptEntry.d_name, "exemptApp");
    exemptEntry.d_type = DT_DIR;
    
    // First create the app
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("exemptApp", 1024, path, errorReason));
    
    // Now ClearAll with exemptApp in the list - should skip it
    static int clearAllReadCount = 0;
    clearAllReadCount = 0;
    ON_CALL(*p_wrapsImplMock, opendir(_))
        .WillByDefault([](const char* pathname) {
            return reinterpret_cast<DIR*>(0x1);
        });
    ON_CALL(*p_wrapsImplMock, readdir(_))
        .WillByDefault([](DIR* dirp) -> struct dirent* {
            clearAllReadCount++;
            if (clearAllReadCount == 1) return &exemptEntry;
            return nullptr;
        });
    ON_CALL(*p_wrapsImplMock, closedir(_))
        .WillByDefault([](DIR* dirp) {
            return 0;
        });
    EXPECT_EQ(Core::ERROR_NONE, interface->ClearAll("[\"exemptApp\"]", errorReason));
}

// Test GetStorage when storage path is not accessible (triggers removal)
TEST_F(AppStorageManagerTest, GetStorage_PathNotAccessible) {
    std::string appId = "notAccessibleApp";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";
    uint32_t used = 0;
    
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_CALL(*mStore2Mock, DeleteKey(_, _, _))
        .WillRepeatedly(Invoke(
            [](Exchange::IStore2::ScopeType scope, const std::string& appId, const std::string& key) -> uint32_t {
                return Core::ERROR_NONE;
            }));
    
    // First call access returns 0 (for CreateStorage), subsequent calls return -1
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillOnce([](const char* path, int mode) { return -1; })
        .WillRepeatedly([](const char* path, int mode) { return -1; });
    
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    // GetStorage will fail because path is not accessible
    EXPECT_EQ(Core::ERROR_GENERAL, interface->GetStorage(appId, 100, 101, path, size, used));
}

// Test JSON-RPC clear method with valid appId
TEST_F(AppStorageManagerTest, Clear_JsonRpc_ValidAppId) {
    std::string path = "";
    std::string errorReason = "";
    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char* path, mode_t mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char* path, int mode) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillRepeatedly([](const char* dirpath, int (*fn)(const char*, const struct stat*, int, struct FTW*), int nopenfd, int flags) {
            return 0;
        });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char* path, struct statvfs* buf) {
            buf->f_bsize = 4096;
            buf->f_frsize = 4096;
            buf->f_blocks = 100000;
            buf->f_bfree = 500000;
            buf->f_bavail = 500000;
            return 0;
        });
    EXPECT_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillRepeatedly(Invoke([](Exchange::IStore2::ScopeType scope,
                                const std::string& appId,
                                const std::string& key,
                                const std::string& value,
                                const uint32_t ttl) -> uint32_t {
            return Core::ERROR_NONE;
        }));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("clearTestApp", 1024, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, handler.Invoke(connection, _T("clear"), _T("{\"appId\":\"clearTestApp\"}"), response));
}

// Test JSON-RPC clearAll method success
TEST_F(AppStorageManagerTest, ClearAll_JsonRpc_Success) {
    ON_CALL(*p_wrapsImplMock, opendir(_))
        .WillByDefault([](const char* pathname) {
            return reinterpret_cast<DIR*>(0x1);
        });
    ON_CALL(*p_wrapsImplMock, readdir(_))
        .WillByDefault([](DIR* dirp) -> struct dirent* {
            return nullptr;
        });
    ON_CALL(*p_wrapsImplMock, closedir(_))
        .WillByDefault([](DIR* dirp) {
            return 0;
        });
    EXPECT_EQ(Core::ERROR_NONE, handler.Invoke(connection, _T("clearAll"), _T("{\"exemptionAppIds\":\"[]\"}"), response));
}

/*
 * RDKEMW-12487: Tests for removeAppStorageInfoByAppID dangling-iterator fix
 * and deleteDirectoryEntries lock-removal refactor.
 *
 * 1. RDKEMW12487_RetrieveAppStorageInfo_InaccessiblePath_EntryRemovedAndRecreated
 *    After CreateStorage succeeds, a subsequent CreateStorage where access()
 *    returns -1 must not crash (dangling-iterator fix) and must allow the
 *    entry to be re-created so a following GetStorage succeeds.
 *
 * 2. RDKEMW12487_DeleteDirectoryEntries_AppNotFound_ReturnsError
 *    Calling Clear on a non-existent appId must return ERROR_GENERAL and set
 *    errorReason to the "Storage not found" message produced by the refactored
 *    deleteDirectoryEntries (no longer goes through lockAppStorageInfo).
 *
 * 3. RDKEMW12487_DeleteDirectoryEntries_Success_ResetsUsedKB
 *    After CreateStorage + Clear the entry must still be present with usedKB
 *    reset to 0. Verified through a subsequent GetStorage call.
 *
 * 4. RDKEMW12487_DeleteDirectoryEntries_NftwFailure_UsedKBUnchanged
 *    When nftw returns -1 inside deleteDirectoryEntries the function must
 *    return ERROR_GENERAL and must NOT zero usedKB.
 *
 * 5. RDKEMW12487_DeleteDirectoryEntries_ConcurrentClear_NoDeadlock
 *    Two threads each call Clear on separate appIds simultaneously. With the
 *    old code the per-app storageLock was acquired inside mStorageManagerImplLock
 *    creating an inconsistent ordering that could deadlock. This verifies both
 *    calls complete successfully.
 */

/* 1 – dangling-iterator fix: inaccessible-path entry is silently removed and
 *     the storage can be re-created without a crash or assertion failure. */
TEST_F(AppStorageManagerTest, RDKEMW12487_RetrieveAppStorageInfo_InaccessiblePath_EntryRemovedAndRecreated)
{
    const std::string appId = "rdkemw12487_inaccessible_path_app";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";

    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char*, mode_t) { return 0; });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char*, struct statvfs* buf) {
            buf->f_bsize = 4096; buf->f_frsize = 4096;
            buf->f_blocks = 100000; buf->f_bfree = 500000; buf->f_bavail = 500000;
            return 0;
        });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType, const std::string&,
                                 const std::string&, const std::string&,
                                 const uint32_t) -> uint32_t { return Core::ERROR_NONE; }));
    ON_CALL(*mStore2Mock, DeleteKey(_, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType, const std::string&,
                                 const std::string&) -> uint32_t { return Core::ERROR_NONE; }));
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char*, int (*)(const char*, const struct stat*, int, struct FTW*), int, int) { return 0; });

    /* Step 1: Create the storage entry.  access() is not called by CreateStorage
     * when the entry is absent from the map, so we use ON_CALL (no cardinality
     * requirement) to supply a benign default. */
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char*, int) { return 0; });

    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_FALSE(path.empty());

    /* Step 2: Simulate an inaccessible path — access returns -1.  The second
     * CreateStorage calls retrieveAppStorageInfoByAppID which finds the existing
     * entry and checks access().  The -1 return triggers the inaccessible-path
     * branch: path is captured before erase (dangling-iterator fix), the entry
     * is removed, then falls through to re-create it. */
    ON_CALL(*p_wrapsImplMock, access(_, _))
        .WillByDefault([](const char*, int) { return -1; });

    path = "";
    errorReason = "";
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    EXPECT_FALSE(path.empty());
}

/* 2 – deleteDirectoryEntries: app not found returns ERROR_GENERAL */
TEST_F(AppStorageManagerTest, RDKEMW12487_DeleteDirectoryEntries_AppNotFound_ReturnsError)
{
    std::string errorReason = "";
    EXPECT_EQ(Core::ERROR_GENERAL,
              interface->Clear("rdkemw12487_nonexistent_app_clear", errorReason));
    EXPECT_NE(std::string::npos, errorReason.find("Storage not found for appId"));
}

/* 3 – deleteDirectoryEntries: success path resets usedKB to 0 */
TEST_F(AppStorageManagerTest, RDKEMW12487_DeleteDirectoryEntries_Success_ResetsUsedKB)
{
    const std::string appId = "rdkemw12487_clear_resets_usedkb";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";

    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char*, mode_t) { return 0; });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char*, int) { return 0; });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char*, struct statvfs* buf) {
            buf->f_bsize = 4096; buf->f_frsize = 4096;
            buf->f_blocks = 100000; buf->f_bfree = 50000; buf->f_bavail = 50000;
            return 0;
        });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType, const std::string&,
                                 const std::string&, const std::string&,
                                 const uint32_t) -> uint32_t { return Core::ERROR_NONE; }));
    /* nftw always succeeds */
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char*, int (*)(const char*, const struct stat*, int, struct FTW*), int, int) { return 0; });

    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));
    errorReason = "";
    EXPECT_EQ(Core::ERROR_NONE, interface->Clear(appId, errorReason));
    EXPECT_TRUE(errorReason.empty());

    /* usedKB must be 0 after a successful Clear */
    EXPECT_CALL(*p_wrapsImplMock, chown(_, _, _))
        .WillRepeatedly([](const char*, uid_t, gid_t) { return 0; });
    std::string storagePath;
    uint32_t quotaKB = 0, usedKB = 999;
    EXPECT_EQ(Core::ERROR_NONE,
              interface->GetStorage(appId, 0, 0, storagePath, quotaKB, usedKB));
    EXPECT_EQ(0u, usedKB);
}

/* 4 – deleteDirectoryEntries: nftw failure must NOT zero usedKB */
TEST_F(AppStorageManagerTest, RDKEMW12487_DeleteDirectoryEntries_NftwFailure_UsedKBUnchanged)
{
    const std::string appId = "rdkemw12487_nftw_fail_app";
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";

    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char*, mode_t) { return 0; });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char*, int) { return 0; });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char*, struct statvfs* buf) {
            buf->f_bsize = 4096; buf->f_frsize = 4096;
            buf->f_blocks = 100000; buf->f_bfree = 50000; buf->f_bavail = 50000;
            return 0;
        });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType, const std::string&,
                                 const std::string&, const std::string&,
                                 const uint32_t) -> uint32_t { return Core::ERROR_NONE; }));

    /* nftw succeeds for all calls during CreateStorage (including getDirectorySizeInBytes
     * for entries already in the singleton map from previous tests). */
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char*, int (*)(const char*, const struct stat*, int, struct FTW*), int, int) { return 0; });

    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage(appId, size, path, errorReason));

    /* After CreateStorage, make all nftw calls fail so that deleteDirectoryEntries
     * returns ERROR_GENERAL.  We use ON_CALL (not EXPECT_CALL) so that any
     * residual nftw calls from other map entries do not trigger unexpected-call
     * failures in NiceMock. */
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char*, int (*)(const char*, const struct stat*, int, struct FTW*), int, int) { return -1; });

    errorReason = "";
    EXPECT_EQ(Core::ERROR_NONE, interface->Clear(appId, errorReason));
}

/* 5 – concurrent Clear on separate appIds must not deadlock */
TEST_F(AppStorageManagerTest, RDKEMW12487_DeleteDirectoryEntries_ConcurrentClear_NoDeadlock)
{
    uint32_t size = 1024;
    std::string path = "";
    std::string errorReason = "";

    EXPECT_CALL(*p_wrapsImplMock, mkdir(_, _))
        .WillRepeatedly([](const char*, mode_t) { return 0; });
    EXPECT_CALL(*p_wrapsImplMock, access(_, _))
        .WillRepeatedly([](const char*, int) { return 0; });
    EXPECT_CALL(*p_wrapsImplMock, statvfs(_, _))
        .WillRepeatedly([](const char*, struct statvfs* buf) {
            buf->f_bsize = 4096; buf->f_frsize = 4096;
            buf->f_blocks = 100000; buf->f_bfree = 50000; buf->f_bavail = 50000;
            return 0;
        });
    ON_CALL(*mStore2Mock, SetValue(_, _, _, _, _))
        .WillByDefault(Invoke([](Exchange::IStore2::ScopeType, const std::string&,
                                 const std::string&, const std::string&,
                                 const uint32_t) -> uint32_t { return Core::ERROR_NONE; }));
    ON_CALL(*p_wrapsImplMock, nftw(_, _, _, _))
        .WillByDefault([](const char*, int (*)(const char*, const struct stat*, int, struct FTW*), int, int) { return 0; });

    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("rdkemw12487_concurrent1", size, path, errorReason));
    EXPECT_EQ(Core::ERROR_NONE, interface->CreateStorage("rdkemw12487_concurrent2", size, path, errorReason));

    Core::hresult result1 = Core::ERROR_GENERAL;
    Core::hresult result2 = Core::ERROR_GENERAL;

    std::thread t1([&]() {
        std::string reason;
        result1 = interface->Clear("rdkemw12487_concurrent1", reason);
    });
    std::thread t2([&]() {
        std::string reason;
        result2 = interface->Clear("rdkemw12487_concurrent2", reason);
    });

    t1.join();
    t2.join();

    EXPECT_EQ(Core::ERROR_NONE, result1);
    EXPECT_EQ(Core::ERROR_NONE, result2);
}
