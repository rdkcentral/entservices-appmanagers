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

// using jsoncpp instead of Thunders code::json, because of slash escaping.
// In core::json "/path" will be serialized to either "\/path" (normal case) 
// or just path (without quotation, if quotation disabled using path.SetQuoted(false))
#include <json/json.h>
#include "tracing/Logging.h"
#include <string>
#include <utility>
#include <vector>
#include "ApplicationConfiguration.h"
#include "RuntimeConfiguration.h"
#include "AIConfiguration.h"

namespace WPEFramework
{
namespace PluginHost {
class IShell;
}

namespace Plugin
{

//    struct ApplicationConfiguration;

    class DobbySpecGenerator
    {
        public:
            DobbySpecGenerator(AIConfiguration& aiConfiguration);
            virtual ~DobbySpecGenerator();

            bool generate(const ApplicationConfiguration& config, const RuntimeConfiguration& runtimeConfig,
                          PluginHost::IShell* service, std::string& outputJsonString);
            bool generate(const ApplicationConfiguration& config, const RuntimeConfiguration& runtimeConfig,
                          std::string& outputJsonString)
            {
                return generate(config, runtimeConfig, nullptr, outputJsonString);
            }

            /**
             * Sets the path to a pre-generated GStreamer plugin registry to
             * bind-mount read-only into every container.  Mirrors
             * appinfrastructure DobbySpecGenerator::setGstreamerRegistryPath().
             * Only sets the path if the file exists at call time.
             */
            void setGstreamerRegistryPath(const std::string& registryPath);
            static void parseCapabilities(const std::string& serializedCapabilities,
                              std::vector<std::pair<std::string, std::string>>& parsedCapabilities);
            static bool hasCapability(const std::vector<std::pair<std::string, std::string>>& capabilities,
                           const std::string& capabilityName);

        private:
            Json::Value createEnvVars(const ApplicationConfiguration& config,
                                      const RuntimeConfiguration& runtimeConfig,
                                      const std::vector<std::pair<std::string, std::string>>& capabilities,
                                      PluginHost::IShell* service) const;
            Json::Value createMounts(const ApplicationConfiguration& config,
                                     const RuntimeConfiguration& runtimeConfig,
                                     const std::vector<std::pair<std::string, std::string>>& capabilities) const;
            Json::Value createRdkPlugins(const ApplicationConfiguration& config,
                                         const RuntimeConfiguration& runtimeConfig,
                                         const std::vector<std::pair<std::string, std::string>>& capabilities) const;
            Json::Value createMinidumpPlugin() const;
            Json::Value createAppServiceSDKPlugin(const ApplicationConfiguration& config,
                                                  const RuntimeConfiguration& runtimeConfig,
                                                  const std::vector<std::pair<std::string, std::string>>& capabilities) const;
            Json::Value createNetworkPlugin(const ApplicationConfiguration& config,
                                            const RuntimeConfiguration& runtimeConfig,
                                            const std::vector<std::pair<std::string, std::string>>& capabilities) const;
            Json::Value createBindMount(const std::string &source,
                                        const std::string &destination,
                                        unsigned long options) const;

            bool shouldEnableGpu(const ApplicationConfiguration& config) const;

            ssize_t getSysMemoryLimit(const ApplicationConfiguration& config, const RuntimeConfiguration& runtimeConfig) const;
            ssize_t getGPUMemoryLimit(const ApplicationConfiguration& config, const RuntimeConfiguration& runtimeConfig) const;
            bool getVpuEnabled(const ApplicationConfiguration& config, const RuntimeConfiguration& runtimeConfig, std::vector<std::pair<std::string, std::string>>& capabilities) const;
            std::string getCpuCores();
            void populateClassicPlugins(const ApplicationConfiguration& config, const RuntimeConfiguration& runtimeConfig, Json::Value& spec);
            Json::Value createEthanLogPlugin(const ApplicationConfiguration& config, const RuntimeConfiguration& runtimeConfig) const;
            Json::Value createMulticastSocketPlugin(const ApplicationConfiguration& config, const RuntimeConfiguration& runtimeConfig) const;
            Json::Value createIonMemoryPlugin() const;
            Json::Value createThunderPlugin(const ApplicationConfiguration& config,
                                            const std::vector<std::pair<std::string, std::string>>& capabilities) const;
            Json::Value createOpenCDMPlugin(const ApplicationConfiguration& config, const RuntimeConfiguration& runtimeConfig) const;
            Json::Value createPrivateDataMount(const RuntimeConfiguration& runtimeConfig) const;
            void createFkpsMounts(const ApplicationConfiguration& config, const RuntimeConfiguration& runtimeConfig, Json::Value& spec) const;
            Json::Value createTmpfsMount(const std::string &mntDestination,
                                 unsigned long mntOptions) const;
            Json::Value createResourceManagerMount(const ApplicationConfiguration& config) const;
            Json::Value getWorkingDir(const ApplicationConfiguration& config, const RuntimeConfiguration& runtimeConfig) const;
            void initialiseIonHeapsJson();
            void initialiseDefaultLogLevels();
            std::string encodeURL(std::string url) const;
            std::string getCapabilityValue(const std::vector<std::pair<std::string, std::string>>& capabilities,
                                       const std::string& capabilityName) const;
	    void addHolePunchPortToSpec(Json::Value &spec, in_port_t port) const;
            void fillMissingJson(Json::Value& base, const Json::Value& defaults);

            // Log level bit flags — must match packagemanager::IPackage::LogLevel values
            enum class LogLevel : unsigned
            {
                Fatal     = 0x01,
                Error     = 0x02,
                Warning   = 0x04,
                Info      = 0x08,
                Debug     = 0x10,
                Milestone = 0x20,
            };

            Json::Value mIonMemoryPluginData;
	    std::string mPackageMountPoint;
	    std::string mRuntimeMountPoint;
            std::string mGstRegistrySourcePath;
            std::string mGstRegistryDestinationPath;
            AIConfiguration* mAIConfiguration;
            unsigned mDefaultLoggingMask;   ///< pre-computed from aisettings defaultAllowedLogLevels
    };
} /* namespace Plugin */
} /* namespace WPEFramework */
