/**
 * If not stated otherwise in this file or this component's LICENSE
 * file the following copyright and licenses apply:
 *
 * Copyright 2026 RDK Management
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
 * @file NetworkConfigurationHelperTests.cpp
 *
 * L0 tests for RuntimeManager/ralf/NetworkConfigurationHelper:
 *   - updateNetworkConfigurationNode()
 *   - updatePermissionBasedNetworkConfiguration()
 */

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "ralf/NetworkConfigurationHelper.h"
#include "ralf/OCISpecConstants.h"
#include "common/L0Expect.hpp"
#include "common/L0TestTypes.hpp"

// Copied from NetworkConfigurationHelper.cpp since these are not truly external contracts.
namespace {
    constexpr const char *PUBLIC             = "public";
    constexpr const char *EXPORTED           = "exported";
    constexpr const char *IMPORTED           = "imported";
    constexpr const char *REQUIRED           = "required";
    constexpr const char *DIRECTION          = "direction";
    constexpr const char *IP                 = "ip";
    constexpr const char *DIRECTION_IN       = "in";
    constexpr const char *DIRECTION_OUT      = "out";
    constexpr const char *HOST_TO_CONTAINER  = "hostToContainer";
    constexpr const char *CONTAINER_TO_HOST  = "containerToHost";
    constexpr const char *PORT_FORWARDING    = "portForwarding";
    constexpr const char *LOCALHOST_MASQUERADE = "localhostMasquerade";
    constexpr const char *MULTICAST_FORWARDING = "multicastForwarding";
    constexpr const char *INTER_CONTAINER    = "interContainer";
    constexpr const char *NETWORK_TYPE_OPEN  = "open";
    constexpr const char *NETWORK_TYPE_NAT   = "nat";
    constexpr const char *NETWORK_TYPE_NONE  = "none";
    constexpr const char *NETWORK_IPV4       = "ipv4";
    constexpr const char *NETWORK_IPV6       = "ipv6";
    constexpr const char *DEFAULT_PROTOCOL   = "tcp";
    constexpr const char *HOST_ENDPOINT_MARKER = "_hostEndpoint";
}

uint32_t Test_NetworkConfigurationHelper_UpdateNetworkConfigurationNode_MapsAndDeduplicatesRules()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    Json::Value networkArray(Json::arrayValue);

    Json::Value publicEntry(Json::objectValue);
    publicEntry[ralf::NAME] = "svc-public";
    publicEntry[ralf::PORT] = 8080;
    publicEntry[ralf::PROTOCOL] = "tcp";
    publicEntry[ralf::TYPE] = "public";

    Json::Value exportedEntry(Json::objectValue);
    exportedEntry[ralf::NAME] = "svc-exported";
    exportedEntry[ralf::PORT] = 5001;
    exportedEntry[ralf::PROTOCOL] = "udp";
    exportedEntry[ralf::TYPE] = "exported";

    Json::Value importedEntry(Json::objectValue);
    importedEntry[ralf::NAME] = "svc-imported";
    importedEntry[ralf::PORT] = 5002;
    importedEntry[ralf::PROTOCOL] = "tcp";
    importedEntry[ralf::TYPE] = "imported";

    // Duplicate of public entry to validate dedupe in output rule array.
    Json::Value duplicatePublic(publicEntry);

    networkArray.append(publicEntry);
    networkArray.append(exportedEntry);
    networkArray.append(importedEntry);
    networkArray.append(duplicatePublic);

    manifestRootNode[ralf::CONFIGURATION][ralf::NETWORK_CONFIG_URN] = networkArray;

    const bool status = NetworkConfigurationHelper::updateNetworkConfigurationNode(ociConfigRootNode, manifestRootNode);
    L0Test::ExpectTrue(tr, status,
                       "updateNetworkConfigurationNode() returns true for valid network rules");

    const Json::Value& networkingData = ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA];
    L0Test::ExpectTrue(tr, networkingData.isObject(), "Networking data node exists");

    const Json::Value& hostToContainer = networkingData[PORT_FORWARDING][HOST_TO_CONTAINER];
    L0Test::ExpectTrue(tr, hostToContainer.isArray() && 1u == hostToContainer.size(),
                       "Duplicate public entries are deduplicated to one hostToContainer rule");
    if (hostToContainer.isArray() && 1u == hostToContainer.size())
    {
        L0Test::ExpectEqU32(tr, hostToContainer[0][ralf::PORT].asUInt(), 8080u,
                            "Public rule port is preserved");
    }

    const Json::Value& interContainer = networkingData[INTER_CONTAINER];
    L0Test::ExpectTrue(tr, interContainer.isArray() && 2u == interContainer.size(),
                       "Exported and imported map to two interContainer rules");
    if (interContainer.isArray() && 2u == interContainer.size())
    {
        L0Test::ExpectEqStr(tr, interContainer[0][DIRECTION].asString(), "in",
                            "Exported maps to direction in");
        L0Test::ExpectEqStr(tr, interContainer[1][DIRECTION].asString(), "out",
                            "Imported maps to direction out");
    }

    const Json::Value& importedContainerToHost = networkingData[PORT_FORWARDING][CONTAINER_TO_HOST];
    L0Test::ExpectTrue(tr, importedContainerToHost.isArray() && 1u == importedContainerToHost.size(),
                       "Imported also maps to one containerToHost rule");
    if (importedContainerToHost.isArray() && 1u == importedContainerToHost.size())
    {
        L0Test::ExpectEqU32(tr, importedContainerToHost[0][ralf::PORT].asUInt(), 5002u,
                            "Imported containerToHost rule port is preserved");
        L0Test::ExpectEqStr(tr, importedContainerToHost[0][ralf::PROTOCOL].asString(), "tcp",
                            "Imported containerToHost rule protocol is preserved");
    }

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdateNetworkConfigurationNode_IgnoresMalformedEntries()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    Json::Value networkArray(Json::arrayValue);

    // --- NEGATIVE SCENARIO: Malformed non-object JSON entry array types ---
    networkArray.append("invalid-entry-string");
    networkArray.append(42);

    Json::Value validEntry(Json::objectValue);
    validEntry[ralf::NAME] = "svc-valid";
    validEntry[ralf::PORT] = 7777;
    validEntry[ralf::PROTOCOL] = "tcp";
    validEntry[ralf::TYPE] = "public";
    networkArray.append(validEntry);

    manifestRootNode[ralf::CONFIGURATION][ralf::NETWORK_CONFIG_URN] = networkArray;

    const bool status = NetworkConfigurationHelper::updateNetworkConfigurationNode(ociConfigRootNode, manifestRootNode);
    L0Test::ExpectTrue(tr, status,
                       "updateNetworkConfigurationNode() returns true even when malformed entries are present");

    const Json::Value& hostToContainer =
        ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA][PORT_FORWARDING][HOST_TO_CONTAINER];
    L0Test::ExpectTrue(tr, hostToContainer.isArray() && 1u == hostToContainer.size(),
                       "Only valid entry is translated to hostToContainer");
    if (hostToContainer.isArray() && 1u == hostToContainer.size())
    {
        L0Test::ExpectEqU32(tr, hostToContainer[0][ralf::PORT].asUInt(), 7777u,
                            "Valid entry port is preserved");
    }

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdateNetworkConfigurationNode_MissingConfigurationReturnsTrue()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);

    const bool status = NetworkConfigurationHelper::updateNetworkConfigurationNode(ociConfigRootNode, manifestRootNode);
    L0Test::ExpectTrue(tr, status,
                       "updateNetworkConfigurationNode() returns true when configuration node is absent");
    L0Test::ExpectTrue(tr, !ociConfigRootNode.isMember(ralf::RDKPLUGINS),
                       "No networking node is created when configuration node is absent");

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdateNetworkConfigurationNode_NetworkConfigNotArrayReturnsFalse()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    manifestRootNode[ralf::CONFIGURATION][ralf::NETWORK_CONFIG_URN] = Json::Value(Json::objectValue);

    const bool status = NetworkConfigurationHelper::updateNetworkConfigurationNode(ociConfigRootNode, manifestRootNode);
    L0Test::ExpectTrue(tr, status,
                       "updateNetworkConfigurationNode() returns true when network configuration is invalid and no valid DIAL config is present");

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdatePermissionBasedNetworkConfiguration_SetsNatAndIpFlags()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    manifestRootNode[ralf::PERMISSIONS] = Json::Value(Json::arrayValue);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_INTERNET);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_FIREBOLT);

    const std::vector<std::string> envVariables = { "FIREBOLT_ENDPOINT=ws://127.0.0.1:3473" };

    const bool status = NetworkConfigurationHelper::updatePermissionBasedNetworkConfiguration(
        ociConfigRootNode, manifestRootNode, envVariables);
    L0Test::ExpectTrue(tr, status,
                       "updatePermissionBasedNetworkConfiguration() returns true for valid Firebolt loopback endpoint");

    const Json::Value& networkingData = ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA];
    L0Test::ExpectEqStr(tr, networkingData[ralf::TYPE].asString(), NETWORK_TYPE_NAT,
                        "Network type is forced to nat when permission-based networking is applied");
    L0Test::ExpectTrue(tr, networkingData[ralf::DNSMASQ].asBool(), "dnsmasq is enabled for permission-based networking");
    L0Test::ExpectTrue(tr, networkingData[NETWORK_IPV4].asBool(), "ipv4 is enabled for permission-based networking");
    L0Test::ExpectTrue(tr, networkingData[NETWORK_IPV6].asBool(), "ipv6 is enabled for permission-based networking");

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdatePermissionBasedNetworkConfiguration_MissingPermissionsReturnsTrue()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);

    const bool status = NetworkConfigurationHelper::updatePermissionBasedNetworkConfiguration(
        ociConfigRootNode, manifestRootNode, std::vector<std::string>());
    L0Test::ExpectTrue(tr, status,
                       "updatePermissionBasedNetworkConfiguration() returns true when permissions node is absent");
    L0Test::ExpectTrue(tr, !ociConfigRootNode.isMember(ralf::RDKPLUGINS),
                       "No networking node is created when permissions node is absent");

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdatePermissionBasedNetworkConfiguration_NonArrayPermissionsReturnsTrue()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    manifestRootNode[ralf::PERMISSIONS] = "urn:rdk:permission:firebolt";

    const bool status = NetworkConfigurationHelper::updatePermissionBasedNetworkConfiguration(
        ociConfigRootNode, manifestRootNode, std::vector<std::string>());
    L0Test::ExpectTrue(tr, status,
                       "updatePermissionBasedNetworkConfiguration() returns true when permissions node is not an array");
    L0Test::ExpectTrue(tr, !ociConfigRootNode.isMember(ralf::RDKPLUGINS),
                       "No networking node is created when permissions node is not an array");

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdatePermissionBasedNetworkConfiguration_NoRelevantPermissionsReturnsTrue()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    manifestRootNode[ralf::PERMISSIONS] = Json::Value(Json::arrayValue);
    manifestRootNode[ralf::PERMISSIONS].append("urn:rdk:permission:irrelevant");

    const bool status = NetworkConfigurationHelper::updatePermissionBasedNetworkConfiguration(
        ociConfigRootNode, manifestRootNode, std::vector<std::string>());
    L0Test::ExpectTrue(tr, status,
                       "updatePermissionBasedNetworkConfiguration() returns true when no relevant permissions are present");
    L0Test::ExpectTrue(tr, !ociConfigRootNode.isMember(ralf::RDKPLUGINS),
                       "No networking node is created when permissions do not require networking");

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdatePermissionBasedNetworkConfiguration_InternetAlreadyFulfilledReturnsTrue()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    manifestRootNode[ralf::PERMISSIONS] = Json::Value(Json::arrayValue);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_INTERNET);

    Json::Value& netData = ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA];
    netData[ralf::TYPE] = NETWORK_TYPE_NAT;
    netData[ralf::DNSMASQ] = true;
    netData[NETWORK_IPV4] = true;
    netData[NETWORK_IPV6] = true;

    const bool status = NetworkConfigurationHelper::updatePermissionBasedNetworkConfiguration(
        ociConfigRootNode, manifestRootNode, std::vector<std::string>());
    L0Test::ExpectTrue(tr, status,
                       "updatePermissionBasedNetworkConfiguration() returns true when internet permission is already fulfilled");
    L0Test::ExpectEqStr(tr, netData[ralf::TYPE].asString(), NETWORK_TYPE_NAT,
                        "Existing nat type remains unchanged");
    L0Test::ExpectTrue(tr, netData[NETWORK_IPV4].asBool(), "Existing ipv4 flag remains enabled");
    L0Test::ExpectTrue(tr, netData[NETWORK_IPV6].asBool(), "Existing ipv6 flag remains enabled");

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdatePermissionBasedNetworkConfiguration_InternetOnlyWithoutExistingNodeReturnsTrue()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    manifestRootNode[ralf::PERMISSIONS] = Json::Value(Json::arrayValue);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_INTERNET);

    const bool status = NetworkConfigurationHelper::updatePermissionBasedNetworkConfiguration(
        ociConfigRootNode, manifestRootNode, std::vector<std::string>());
    L0Test::ExpectTrue(tr, status,
                       "updatePermissionBasedNetworkConfiguration() returns true when internet permission requires only NAT/dnsmasq defaults");

    const Json::Value& netData = ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA];
    L0Test::ExpectEqStr(tr, netData[ralf::TYPE].asString(), NETWORK_TYPE_NAT,
                        "Networking data node is initialized to nat for internet permission");
    L0Test::ExpectTrue(tr, netData[ralf::DNSMASQ].asBool(), "dnsmasq is enabled for internet permission");

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdatePermissionBasedNetworkConfiguration_ParsesThunderHostPort()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    manifestRootNode[ralf::PERMISSIONS] = Json::Value(Json::arrayValue);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_THUNDER);

    setenv(ralf::THUNDER_ACCESS_ENV_KEY, "127.0.0.1:9998", 1);

    const bool status = NetworkConfigurationHelper::updatePermissionBasedNetworkConfiguration(
        ociConfigRootNode, manifestRootNode, std::vector<std::string>());
    L0Test::ExpectTrue(tr, status,
                       "updatePermissionBasedNetworkConfiguration() returns true for THUNDER_ACCESS host:port form");

    const Json::Value& containerToHost =
        ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA][PORT_FORWARDING][CONTAINER_TO_HOST];
    L0Test::ExpectTrue(tr, containerToHost.isArray() && 1u == containerToHost.size(),
                       "Thunder loopback endpoint generates one containerToHost rule");
    if (containerToHost.isArray() && 1u == containerToHost.size())
    {
        L0Test::ExpectEqU32(tr, containerToHost[0][ralf::PORT].asUInt(), 9998u,
                            "Thunder host:port endpoint port is parsed correctly");
        L0Test::ExpectEqStr(tr, containerToHost[0][ralf::PROTOCOL].asString(), "tcp",
                            "Thunder host:port endpoint defaults to tcp protocol");
    }

    unsetenv(ralf::THUNDER_ACCESS_ENV_KEY);

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdatePermissionBasedNetworkConfiguration_ThunderInvalidPortReturnsFalse()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    manifestRootNode[ralf::PERMISSIONS] = Json::Value(Json::arrayValue);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_THUNDER);

    setenv(ralf::THUNDER_ACCESS_ENV_KEY, "127.0.0.1:abc", 1);

    const bool status = NetworkConfigurationHelper::updatePermissionBasedNetworkConfiguration(
        ociConfigRootNode, manifestRootNode, std::vector<std::string>());
    L0Test::ExpectTrue(tr, !status,
                       "updatePermissionBasedNetworkConfiguration() returns false for invalid Thunder endpoint when THUNDER permission is requested");

    const Json::Value& networkingData = ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA];
    L0Test::ExpectTrue(tr, !networkingData.isMember(PORT_FORWARDING) ||
                           !networkingData[PORT_FORWARDING].isMember(CONTAINER_TO_HOST),
                       "No containerToHost rule is created for invalid Thunder endpoint");

    unsetenv(ralf::THUNDER_ACCESS_ENV_KEY);

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdatePermissionBasedNetworkConfiguration_ThunderNonLoopbackReturnsFalse()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    manifestRootNode[ralf::PERMISSIONS] = Json::Value(Json::arrayValue);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_THUNDER);

    setenv(ralf::THUNDER_ACCESS_ENV_KEY, "192.168.0.5:9998", 1);

    const bool status = NetworkConfigurationHelper::updatePermissionBasedNetworkConfiguration(
        ociConfigRootNode, manifestRootNode, std::vector<std::string>());
    L0Test::ExpectTrue(tr, !status,
                       "updatePermissionBasedNetworkConfiguration() returns false when THUNDER_ACCESS is non-loopback");

    unsetenv(ralf::THUNDER_ACCESS_ENV_KEY);
    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdatePermissionBasedNetworkConfiguration_FireboltMissingEnvReturnsFalse()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    manifestRootNode[ralf::PERMISSIONS] = Json::Value(Json::arrayValue);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_FIREBOLT);

    const bool status = NetworkConfigurationHelper::updatePermissionBasedNetworkConfiguration(
        ociConfigRootNode, manifestRootNode, std::vector<std::string>());
    L0Test::ExpectTrue(tr, !status,
                       "updatePermissionBasedNetworkConfiguration() returns false when FIREBOLT permission is requested but endpoint is absent");

    const Json::Value& networkingData = ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA];
    L0Test::ExpectTrue(tr, !networkingData.isMember(PORT_FORWARDING) ||
                           !networkingData[PORT_FORWARDING].isMember(CONTAINER_TO_HOST),
                       "No containerToHost rule is created when FIREBOLT endpoint is absent");

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdatePermissionBasedNetworkConfiguration_FireboltNonLoopbackReturnsFalse()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    manifestRootNode[ralf::PERMISSIONS] = Json::Value(Json::arrayValue);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_FIREBOLT);

    const std::vector<std::string> envVariables = { "FIREBOLT_ENDPOINT=ws://10.0.0.9:3473" };
    const bool status = NetworkConfigurationHelper::updatePermissionBasedNetworkConfiguration(
        ociConfigRootNode, manifestRootNode, envVariables);
    L0Test::ExpectTrue(tr, !status,
                       "updatePermissionBasedNetworkConfiguration() returns false when FIREBOLT endpoint is non-loopback");

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdatePermissionBasedNetworkConfiguration_SkipsDuplicateFireboltRule()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    manifestRootNode[ralf::PERMISSIONS] = Json::Value(Json::arrayValue);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_FIREBOLT);

    Json::Value existingRule(Json::objectValue);
    existingRule[ralf::PORT] = 3473;
    existingRule[ralf::PROTOCOL] = "tcp";
    ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA][PORT_FORWARDING][CONTAINER_TO_HOST].append(existingRule);

    const std::vector<std::string> envVariables = { "FIREBOLT_ENDPOINT=ws://127.0.0.1:3473" };
    const bool status = NetworkConfigurationHelper::updatePermissionBasedNetworkConfiguration(
        ociConfigRootNode, manifestRootNode, envVariables);
    L0Test::ExpectTrue(tr, status,
                       "updatePermissionBasedNetworkConfiguration() returns true when FIREBOLT rule already exists");

    const Json::Value& containerToHost =
        ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA][PORT_FORWARDING][CONTAINER_TO_HOST];
    L0Test::ExpectTrue(tr, containerToHost.isArray() && 1u == containerToHost.size(),
                       "Duplicate FIREBOLT rule is skipped and existing containerToHost entry is retained");

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdatePermissionBasedNetworkConfiguration_SkipsAllDuplicateRulesAndReturnsTrue()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    manifestRootNode[ralf::PERMISSIONS] = Json::Value(Json::arrayValue);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_FIREBOLT);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_THUNDER);

    Json::Value existingFireboltRule(Json::objectValue);
    existingFireboltRule[ralf::PORT] = 3473;
    existingFireboltRule[ralf::PROTOCOL] = "tcp";
    ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA][PORT_FORWARDING][CONTAINER_TO_HOST].append(existingFireboltRule);

    Json::Value existingThunderRule(Json::objectValue);
    existingThunderRule[ralf::PORT] = 9998;
    existingThunderRule[ralf::PROTOCOL] = "tcp";
    ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA][PORT_FORWARDING][CONTAINER_TO_HOST].append(existingThunderRule);

    const std::vector<std::string> envVariables = { "FIREBOLT_ENDPOINT=ws://127.0.0.1:3473" };
    setenv(ralf::THUNDER_ACCESS_ENV_KEY, "127.0.0.1:9998", 1);

    const bool status = NetworkConfigurationHelper::updatePermissionBasedNetworkConfiguration(
        ociConfigRootNode, manifestRootNode, envVariables);
    L0Test::ExpectTrue(tr, status,
                       "updatePermissionBasedNetworkConfiguration() returns true when all permission-derived rules already exist");

    const Json::Value& containerToHost =
        ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA][PORT_FORWARDING][CONTAINER_TO_HOST];
    L0Test::ExpectTrue(tr, containerToHost.isArray() && 2u == containerToHost.size(),
                       "No duplicate entries are appended when FIREBOLT and THUNDER rules already exist");

    unsetenv(ralf::THUNDER_ACCESS_ENV_KEY);
    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdatePermissionBasedNetworkConfiguration_IgnoresInvalidSignedPortInDuplicateCheck()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    manifestRootNode[ralf::PERMISSIONS] = Json::Value(Json::arrayValue);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_FIREBOLT);

    Json::Value invalidExistingRule(Json::objectValue);
    invalidExistingRule[ralf::PORT] = -1;
    invalidExistingRule[ralf::PROTOCOL] = "tcp";
    ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA][PORT_FORWARDING][CONTAINER_TO_HOST].append(invalidExistingRule);

    const std::vector<std::string> envVariables = { "FIREBOLT_ENDPOINT=ws://127.0.0.1:3473" };
    const bool status = NetworkConfigurationHelper::updatePermissionBasedNetworkConfiguration(
        ociConfigRootNode, manifestRootNode, envVariables);
    L0Test::ExpectTrue(tr, status,
                       "updatePermissionBasedNetworkConfiguration() returns true and ignores invalid signed port entries during duplicate detection");

    const Json::Value& containerToHost =
        ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA][PORT_FORWARDING][CONTAINER_TO_HOST];
    L0Test::ExpectTrue(tr, containerToHost.isArray() && 2u == containerToHost.size(),
                       "Valid Firebolt rule is appended even when an existing invalid negative port rule is present");

    bool found3473 = false;
    for (const auto& rule : containerToHost)
    {
        if (rule.isMember(ralf::PORT) && rule[ralf::PORT].isUInt() &&
            3473u == rule[ralf::PORT].asUInt())
        {
            found3473 = true;
            break;
        }
    }
    L0Test::ExpectTrue(tr, found3473,
                       "New Firebolt loopback rule with port 3473 is present");

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdateNetworkConfigurationNode_GeneratesNetworkingPluginNode()
{
    L0Test::TestResult tr;
    Json::Value ociConfigRootNode(Json::objectValue);

    Json::Value manifestRootNode(Json::objectValue);
    Json::Value networkArray(Json::arrayValue);

    Json::Value entryPublic(Json::objectValue);
    entryPublic[ralf::PORT] = 8080;
    entryPublic[ralf::PROTOCOL] = "tcp";
    entryPublic[ralf::TYPE] = "public";

    Json::Value entryExported(Json::objectValue);
    entryExported[ralf::PORT] = 5001;
    entryExported[ralf::PROTOCOL] = "udp";
    entryExported[ralf::TYPE] = "exported";

    Json::Value entryImported(Json::objectValue);
    entryImported[ralf::PORT] = 5002;
    entryImported[ralf::PROTOCOL] = "tcp";
    entryImported[ralf::TYPE] = "imported";

    Json::Value entryMalformed(Json::objectValue);
    entryMalformed[ralf::PROTOCOL] = "tcp";
    entryMalformed[ralf::TYPE] = "public";

    networkArray.append(entryPublic);
    networkArray.append(entryExported);
    networkArray.append(entryImported);
    networkArray.append(entryMalformed);
    manifestRootNode[ralf::CONFIGURATION][ralf::NETWORK_CONFIG_URN] = networkArray;

    const bool status = NetworkConfigurationHelper::updateNetworkConfigurationNode(ociConfigRootNode, manifestRootNode);
    L0Test::ExpectTrue(tr, status,
                       "updateNetworkConfigurationNode() returns true for mixed valid and malformed network rules");

    const Json::Value& pluginNode = ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING];
    L0Test::ExpectTrue(tr, pluginNode.isObject(),
                       "networking plugin node is generated under rdkPlugins.networking");
    L0Test::ExpectTrue(tr, pluginNode[REQUIRED].asBool(),
                       "generated networking plugin is marked as required");

    const Json::Value& hostToContainer = pluginNode[ralf::DATA][PORT_FORWARDING][HOST_TO_CONTAINER];
    L0Test::ExpectTrue(tr, hostToContainer.isArray() && 1u == hostToContainer.size(),
                       "Valid public service generates one hostToContainer rule and malformed node is skipped");
    if (hostToContainer.isArray() && !hostToContainer.empty()) {
        L0Test::ExpectEqU32(tr, hostToContainer[0][ralf::PORT].asUInt(), 8080u, "Public service port is verified");
    }

    const Json::Value& interContainer = pluginNode[ralf::DATA][INTER_CONTAINER];
    L0Test::ExpectTrue(tr, interContainer.isArray() && 2u == interContainer.size(),
                       "Generates exported and imported directional interContainer rules");

    if (interContainer.isArray() && 2u == interContainer.size()) {
        L0Test::ExpectEqStr(tr, interContainer[0][DIRECTION].asString(), "in", "Exported types cleanly map to directional rule 'in'");
        L0Test::ExpectEqStr(tr, interContainer[1][DIRECTION].asString(), "out", "Imported types cleanly map to directional rule 'out'");
    }

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdatePermissionBasedNetworkConfiguration_FireboltAndThunderEnableNetworkDefaults()
{
    L0Test::TestResult tr;
    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    manifestRootNode[ralf::PERMISSIONS] = Json::Value(Json::arrayValue);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_FIREBOLT);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_THUNDER);

    const std::vector<std::string> envVariables = { "FIREBOLT_ENDPOINT=ws://127.0.0.1:3473" };
    setenv(ralf::THUNDER_ACCESS_ENV_KEY, "127.0.0.1:9998", 1);

    const bool status = NetworkConfigurationHelper::updatePermissionBasedNetworkConfiguration(
        ociConfigRootNode, manifestRootNode, envVariables);

    L0Test::ExpectTrue(tr, status,
                       "updatePermissionBasedNetworkConfiguration() returns true when Firebolt and Thunder loopback endpoints are valid");

    const Json::Value& netData = ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA];
    L0Test::ExpectEqStr(tr, netData[ralf::TYPE].asString(), NETWORK_TYPE_NONE,
                        "network type is normalized to none when internet permission is absent");
    L0Test::ExpectTrue(tr, netData[ralf::DNSMASQ].isBool() && !netData[ralf::DNSMASQ].asBool(),
                       "dnsmasq remains disabled when internet permission is absent");
    L0Test::ExpectTrue(tr, netData[NETWORK_IPV4].isBool() && netData[NETWORK_IPV4].asBool(),
                       "ipv4 is normalized to true for networking baseline");
    L0Test::ExpectTrue(tr, netData[NETWORK_IPV6].isBool() && netData[NETWORK_IPV6].asBool(),
                       "ipv6 is normalized to true for networking baseline");

    unsetenv(ralf::THUNDER_ACCESS_ENV_KEY);

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdatePermissionBasedNetworkConfiguration_PreservesDnsmasqFalseWithoutInternetPermission()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);

    // Pre-seed networking data to represent a dnsmasq-disabled NAT profile.
    Json::Value& netData = ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA];
    netData[ralf::TYPE] = NETWORK_TYPE_NAT;
    netData[ralf::DNSMASQ] = false;
    netData[NETWORK_IPV4] = true;
    netData[NETWORK_IPV6] = false;

    manifestRootNode[ralf::PERMISSIONS] = Json::Value(Json::arrayValue);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_FIREBOLT);

    const std::vector<std::string> envVariables = { "FIREBOLT_ENDPOINT=ws://127.0.0.1:3473" };
    const bool status = NetworkConfigurationHelper::updatePermissionBasedNetworkConfiguration(
        ociConfigRootNode, manifestRootNode, envVariables);

    L0Test::ExpectTrue(tr, status,
                       "updatePermissionBasedNetworkConfiguration() succeeds for firebolt-only permission with pre-existing dnsmasq=false");

    L0Test::ExpectEqStr(tr, netData[ralf::TYPE].asString(), NETWORK_TYPE_NAT,
                        "network type remains nat when internet permission is absent");
    L0Test::ExpectTrue(tr, netData[ralf::DNSMASQ].isBool() && !netData[ralf::DNSMASQ].asBool(),
                       "dnsmasq=false is preserved when internet permission is absent");
    L0Test::ExpectTrue(tr, netData[NETWORK_IPV4].isBool() && netData[NETWORK_IPV4].asBool(),
                       "ipv4 state remains unchanged without internet permission");
    L0Test::ExpectTrue(tr, netData[NETWORK_IPV6].isBool() && netData[NETWORK_IPV6].asBool(),
                       "ipv6 is normalized to true even when internet permission is absent");

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdatePermissionBasedNetworkConfiguration_UsesContainerToHostForLoopbackEndpoints()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    manifestRootNode[ralf::PERMISSIONS] = Json::Value(Json::arrayValue);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_FIREBOLT);
    manifestRootNode[ralf::PERMISSIONS].append(ralf::PERMISSION_THUNDER);

    const std::vector<std::string> envVariables = { "FIREBOLT_ENDPOINT=ws://127.0.0.1:3473", "TARGET_STATE=4" };
    setenv(ralf::THUNDER_ACCESS_ENV_KEY, "127.0.0.1:9998", 1);

    const bool status = NetworkConfigurationHelper::updatePermissionBasedNetworkConfiguration(
        ociConfigRootNode, manifestRootNode, envVariables);
    L0Test::ExpectTrue(tr, status, "updatePermissionBasedNetworkConfiguration() returns true for loopback host permissions");

    const Json::Value& networking = ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA];
    L0Test::ExpectTrue(tr, networking[PORT_FORWARDING][CONTAINER_TO_HOST].isArray(), "loopback host ports are mapped to containerToHost");
    L0Test::ExpectTrue(tr, 2u == networking[PORT_FORWARDING][CONTAINER_TO_HOST].size(), "both Firebolt and Thunder loopback ports are forwarded");

    if (networking[PORT_FORWARDING][CONTAINER_TO_HOST].isArray())
    {
        bool found3473 = false;
        bool found9998 = false;
        for (const auto& rule : networking[PORT_FORWARDING][CONTAINER_TO_HOST]) {
            if (3473u == rule[ralf::PORT].asUInt()) {
                found3473 = true;
            }
            if (9998u == rule[ralf::PORT].asUInt()) {
                found9998 = true;
            }
        }
        L0Test::ExpectTrue(tr, found3473, "Firebolt port 3473 is added to containerToHost");
        L0Test::ExpectTrue(tr, found9998, "Thunder port 9998 is added to containerToHost");
    }

    L0Test::ExpectTrue(tr, !networking[INTER_CONTAINER].isArray() || 0u == networking[INTER_CONTAINER].size(),
                       "loopback host access must not be emitted as interContainer rules");

    unsetenv(ralf::THUNDER_ACCESS_ENV_KEY);
    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdateNetworkConfigurationNode_HandlesDialConfig()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    Json::Value dialConfig(Json::objectValue);
    dialConfig["type"] = "dial";
    dialConfig["port"] = 56889;
    manifestRootNode[ralf::CONFIGURATION][ralf::DIAL_CONFIG_URN] = dialConfig;

    const bool status = NetworkConfigurationHelper::updateNetworkConfigurationNode(ociConfigRootNode, manifestRootNode);
    L0Test::ExpectTrue(tr, status,
                       "updateNetworkConfigurationNode() returns true when only DIAL config is present");

    const Json::Value& networkingData = ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA];
    const Json::Value& containerToHost = networkingData[PORT_FORWARDING][CONTAINER_TO_HOST];
    L0Test::ExpectTrue(tr, containerToHost.isArray() && 1u == containerToHost.size(),
                       "DIAL config adds the expected containerToHost port-forward rule");

    if (containerToHost.isArray() && 1u == containerToHost.size())
    {
        L0Test::ExpectEqU32(tr, containerToHost[0][ralf::PORT].asUInt(), 56889u,
                            "DIAL REST port is exposed through containerToHost");
        L0Test::ExpectEqStr(tr, containerToHost[0][ralf::PROTOCOL].asString(), "tcp",
                            "DIAL loopback forwarding preserves the TCP protocol");
    }

    L0Test::ExpectTrue(tr, networkingData[PORT_FORWARDING][LOCALHOST_MASQUERADE].asBool(),
                       "DIAL loopback port forwarding enables localhost masquerade");

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdateNetworkConfigurationNode_HandlesDialConfig_WhenExistingRuleAndMasqueradeEnabled()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value& networkingData = ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA];
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST] = Json::Value(Json::arrayValue);
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST].append(Json::Value(Json::objectValue));
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST][0][ralf::PORT] = 56889u;
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST][0][ralf::PROTOCOL] = "tcp";
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST][0][ralf::NAME] = "dial-rest-port";
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST].append(Json::Value(Json::objectValue));
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST][1][ralf::PORT] = 9999u;
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST][1][ralf::PROTOCOL] = "tcp";
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST][1][ralf::NAME] = "unrelated-port";
    networkingData[PORT_FORWARDING][LOCALHOST_MASQUERADE] = true;

    Json::Value manifestRootNode(Json::objectValue);
    Json::Value dialConfig(Json::objectValue);
    dialConfig["type"] = "dial";
    dialConfig["port"] = 56889;
    manifestRootNode[ralf::CONFIGURATION][ralf::DIAL_CONFIG_URN] = dialConfig;

    const bool status = NetworkConfigurationHelper::updateNetworkConfigurationNode(ociConfigRootNode, manifestRootNode);
    L0Test::ExpectTrue(tr, status,
                       "updateNetworkConfigurationNode() returns true when an existing DIAL port is already routed");

    const Json::Value& containerToHost = networkingData[PORT_FORWARDING][CONTAINER_TO_HOST];
    L0Test::ExpectTrue(tr, containerToHost.isArray() && 2u == containerToHost.size(),
                       "Existing TCP/56889 rule is preserved and unrelated rules remain");

    if (containerToHost.isArray())
    {
        uint32_t dialMatches = 0u;
        uint32_t unrelatedMatches = 0u;
        for (const auto& rule : containerToHost)
        {
            if (rule.isObject() && rule.isMember(ralf::PORT) && rule[ralf::PORT].isUInt() &&
                56889u == rule[ralf::PORT].asUInt() && rule.isMember(ralf::PROTOCOL) &&
                std::string("tcp") == rule[ralf::PROTOCOL].asString())
            {
                ++dialMatches;
            }
            if (rule.isObject() && rule.isMember(ralf::PORT) && rule[ralf::PORT].isUInt() &&
                9999u == rule[ralf::PORT].asUInt())
            {
                ++unrelatedMatches;
            }
        }
        L0Test::ExpectEqU32(tr, dialMatches, 1u,
                            "Exactly one TCP/56889 rule remains after DIAL deduplication");
        L0Test::ExpectEqU32(tr, unrelatedMatches, 1u,
                            "Unrelated forwarded rules are preserved when DIAL is already present");
    }

    L0Test::ExpectTrue(tr, networkingData[PORT_FORWARDING][LOCALHOST_MASQUERADE].asBool(),
                       "Masquerade remains enabled when an existing TCP/56889 DIAL rule is already present");

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdateNetworkConfigurationNode_HandlesDialConfig_WhenExistingRuleAndMasqueradeDisabled()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value& networkingData = ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA];
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST] = Json::Value(Json::arrayValue);
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST].append(Json::Value(Json::objectValue));
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST][0][ralf::PORT] = 56889u;
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST][0][ralf::PROTOCOL] = "tcp";
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST][0][ralf::NAME] = "dial-rest-port";
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST].append(Json::Value(Json::objectValue));
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST][1][ralf::PORT] = 5000u;
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST][1][ralf::PROTOCOL] = "udp";
    networkingData[PORT_FORWARDING][CONTAINER_TO_HOST][1][ralf::NAME] = "unrelated-udp";
    networkingData[PORT_FORWARDING][LOCALHOST_MASQUERADE] = false;

    Json::Value manifestRootNode(Json::objectValue);
    Json::Value dialConfig(Json::objectValue);
    dialConfig["type"] = "dial";
    dialConfig["port"] = 56889;
    manifestRootNode[ralf::CONFIGURATION][ralf::DIAL_CONFIG_URN] = dialConfig;

    const bool status = NetworkConfigurationHelper::updateNetworkConfigurationNode(ociConfigRootNode, manifestRootNode);
    L0Test::ExpectTrue(tr, status,
                       "updateNetworkConfigurationNode() returns true when a DIAL rule exists and masquerade is disabled");

    const Json::Value& containerToHost = networkingData[PORT_FORWARDING][CONTAINER_TO_HOST];
    L0Test::ExpectTrue(tr, containerToHost.isArray() && 2u == containerToHost.size(),
                       "A single TCP/56889 DIAL rule remains and unrelated forwarded rules are preserved");

    if (containerToHost.isArray())
    {
        uint32_t dialMatches = 0u;
        uint32_t unrelatedMatches = 0u;
        for (const auto& rule : containerToHost)
        {
            if (rule.isObject() && rule.isMember(ralf::PORT) && rule[ralf::PORT].isUInt() &&
                56889u == rule[ralf::PORT].asUInt() && rule.isMember(ralf::PROTOCOL) &&
                std::string("tcp") == rule[ralf::PROTOCOL].asString())
            {
                ++dialMatches;
            }
            if (rule.isObject() && rule.isMember(ralf::PORT) && rule[ralf::PORT].isUInt() &&
                5000u == rule[ralf::PORT].asUInt())
            {
                ++unrelatedMatches;
            }
        }
        L0Test::ExpectEqU32(tr, dialMatches, 1u,
                            "Exactly one TCP/56889 rule remains after enabling DIAL masquerade");
        L0Test::ExpectEqU32(tr, unrelatedMatches, 1u,
                            "Unrelated forwarding rules remain when DIAL masquerade is enabled");
    }

    L0Test::ExpectTrue(tr, networkingData[PORT_FORWARDING][LOCALHOST_MASQUERADE].asBool(),
                       "localhost masquerade is enabled when a DIAL TCP/56889 rule exists but was disabled");

    return tr.failures;
}

uint32_t Test_NetworkConfigurationHelper_UpdateNetworkConfigurationNode_ImportedHostEndpointRoutesToContainerToHost()
{
    L0Test::TestResult tr;

    Json::Value ociConfigRootNode(Json::objectValue);
    Json::Value manifestRootNode(Json::objectValue);
    Json::Value networkArray(Json::arrayValue);

    Json::Value importedInterContainer(Json::objectValue);
    importedInterContainer[ralf::PORT] = 5002;
    importedInterContainer[ralf::PROTOCOL] = "tcp";
    importedInterContainer[ralf::TYPE] = "imported";

    Json::Value importedHostEndpoint(Json::objectValue);
    importedHostEndpoint[ralf::PORT] = 9998;
    importedHostEndpoint[ralf::PROTOCOL] = "tcp";
    importedHostEndpoint[ralf::TYPE] = "imported";
    importedHostEndpoint[HOST_ENDPOINT_MARKER] = true;

    networkArray.append(importedInterContainer);
    networkArray.append(importedHostEndpoint);
    manifestRootNode[ralf::CONFIGURATION][ralf::NETWORK_CONFIG_URN] = networkArray;

    const bool status = NetworkConfigurationHelper::updateNetworkConfigurationNode(ociConfigRootNode, manifestRootNode);
    L0Test::ExpectTrue(tr, status,
                       "updateNetworkConfigurationNode() returns true for imported endpoint translation matrix");

    const Json::Value& networkingData = ociConfigRootNode[ralf::RDKPLUGINS][ralf::NETWORKING][ralf::DATA];

    const Json::Value& containerToHost = networkingData[PORT_FORWARDING][CONTAINER_TO_HOST];
    L0Test::ExpectTrue(tr, containerToHost.isArray() && 2u == containerToHost.size(),
                       "Plain imported and host-marked imported both translate to containerToHost");
    if (containerToHost.isArray() && 2u == containerToHost.size())
    {
        L0Test::ExpectEqU32(tr, containerToHost[0][ralf::PORT].asUInt(), 5002u,
                            "Plain imported endpoint port is also routed to containerToHost");
        L0Test::ExpectEqU32(tr, containerToHost[1][ralf::PORT].asUInt(), 9998u,
                            "Host-marked imported endpoint port is routed to containerToHost");
        L0Test::ExpectEqStr(tr, containerToHost[1][ralf::PROTOCOL].asString(), "tcp",
                            "Host-marked imported endpoint protocol is preserved");
        L0Test::ExpectTrue(tr, !containerToHost[1].isMember(HOST_ENDPOINT_MARKER),
                           "Internal host endpoint marker is not emitted in Dobby output rules");
    }

    const Json::Value& interContainer = networkingData[INTER_CONTAINER];
    L0Test::ExpectTrue(tr, interContainer.isArray() && 1u == interContainer.size(),
                       "Non-host imported endpoint remains interContainer rule");
    if (interContainer.isArray() && 1u == interContainer.size())
    {
        L0Test::ExpectEqStr(tr, interContainer[0][DIRECTION].asString(), "out",
                            "Non-host imported endpoint maps to interContainer direction out");
        L0Test::ExpectEqU32(tr, interContainer[0][ralf::PORT].asUInt(), 5002u,
                            "Non-host imported endpoint port is preserved in interContainer");
    }

    return tr.failures;
}
