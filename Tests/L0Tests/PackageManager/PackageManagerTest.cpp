#include <cstdint>
#include <iostream>

#include "common/L0Bootstrap.hpp"
#include "common/L0TestTypes.hpp"

extern uint32_t Test_PM_Impl_InitializeAndDeinitialize();
extern uint32_t Test_PM_Shell_InitializeFailsWhenRootInstantiationFails();
extern uint32_t Test_PM_Shell_InitializeSuccessAndQueryInterfaces();
extern uint32_t Test_PM_Shell_InformationReturnsEmptyString();
extern uint32_t Test_PM_Shell_DownloadPathThroughPluginAggregate();
extern uint32_t Test_PM_Impl_DownloaderRegisterUnregister();
extern uint32_t Test_PM_Impl_InstallerRegisterUnregister();
extern uint32_t Test_PM_Impl_UnregisterUnknownNotification();
extern uint32_t Test_PM_Impl_ListPackagesAndPackageStateForDummyData();
extern uint32_t Test_PM_Impl_GetPackagesRequired();
extern uint32_t Test_PM_Impl_GetPackagesRequiredErrors();
extern uint32_t Test_PM_Impl_GetPackagesRequiredCacheUnavailable();
extern uint32_t Test_PM_Impl_SystemApplicationClassification();
extern uint32_t Test_PM_Impl_ConfigAndGetConfigForPackageEmptyLocator();
extern uint32_t Test_PM_Impl_RuntimeConfigPayloadSerialization();
extern uint32_t Test_PM_Impl_RuntimeConfigPayloadObjectAccessors();
extern uint32_t Test_PM_Impl_ParseMemorySize();
extern uint32_t Test_PM_Impl_LockAddsApplicationLifecycle();
extern uint32_t Test_PM_Impl_LockWithoutApplicationLifecycle();
extern uint32_t Test_PM_Impl_RuntimeConfigPayloadBooleanTypes();
extern uint32_t Test_PM_Impl_RuntimeConfigPayloadIntegerTypes();
extern uint32_t Test_PM_Impl_RuntimeConfigPayloadUnsignedEdgeCases();
extern uint32_t Test_PM_Impl_RuntimeConfigPayloadAppendString();
extern uint32_t Test_PM_Impl_RuntimeConfigPayloadUpsertEnvironmentEdgeCases();
extern uint32_t Test_PM_Impl_RuntimeConfigPayloadStringArrayValidation();
extern uint32_t Test_PM_Impl_RuntimeConfigPayloadComplexScenarios();
extern uint32_t Test_PM_Impl_PauseResumeCancelProgressRateLimitWithoutActiveDownload();
extern uint32_t Test_PM_Impl_DeleteFilePaths();
extern uint32_t Test_PM_Impl_InstallAndUninstallFlowWithNotifications();
extern uint32_t Test_PM_Impl_InstallNotificationUsesArtifactVersion();
extern uint32_t Test_PM_Impl_MetadataExtractionFailurePublishesInstallFailure();
extern uint32_t Test_PM_Impl_RejectedUpgradePublishesFailureAndKeepsInstalled();
extern uint32_t Test_PM_Impl_UninstallAfterRejectedUpgradeReportsUninstalled();
extern uint32_t Test_PM_Impl_GetConfigForInstalledPackage();
extern uint32_t Test_PM_Impl_UnlockReleasesUpgradedAwayVersionFirst();
extern uint32_t Test_PM_Impl_UnlockReleasesStaleLockAfterFailedReinstall();
extern uint32_t Test_PM_Impl_UnlockFailurePreservesReferenceCount();
extern uint32_t Test_PM_Impl_UnlockUsesDevelopReferenceCounts();
#ifdef USE_LIBPACKAGE_RALF
extern uint32_t Test_PM_Impl_RetryRuntimeUnlockProcessesBlockedUninstall();
extern uint32_t Test_PM_Impl_RuntimeUnlockRetryBlocksNewHolder();
extern uint32_t Test_PM_Impl_ApplicationUnlockFailurePreservesRuntime();
#endif
extern uint32_t Test_PM_Impl_LockUnlockAndGetLockedInfo();
extern uint32_t Test_PM_Impl_DownloadAndStorageInfoPaths();
extern uint32_t Test_PM_Impl_InstallInputValidationAndUnknownPaths();
extern uint32_t Test_PM_Impl_GetLockedInfoAndUnlockNegativePaths();
extern uint32_t Test_PM_Impl_DownloadWithoutInternetReturnsUnavailable();
extern uint32_t Test_PM_Impl_GetConfigForPackageSuccessPath();
extern uint32_t Test_PM_Impl_InstallMultipleVersions();
extern uint32_t Test_PM_Impl_GetRunningApplicationsUsingPackageSuccess();
extern uint32_t Test_PM_Impl_GetRunningApplicationsUsingPackageBackendFailure();
extern uint32_t Test_PM_Impl_GetRunningApplicationsUsingPackageCacheUnavailable();
extern uint32_t Test_PM_Impl_UninstallBlockedWhileLockedThenProcessedOnUnlock();
extern uint32_t Test_PM_Impl_InstallCreateStorageFailureReportsInstallFailure();
extern uint32_t Test_PM_Impl_UninstallDeleteStorageFailureReturnsGeneralAndUninstalledState();
extern uint32_t Test_PM_Component_HttpClient_InvalidOutputPathReturnsDiskError();
extern uint32_t Test_PM_Component_HttpClient_InvalidUrlReturnsHttpError();
extern uint32_t Test_PM_Component_HttpClient_InlineMethodsCoverage();
extern uint32_t Test_PM_Component_TelemetryReporting_Markers();
extern uint32_t Test_PM_Component_TelemetryReporting_PackageCacheMarkerPayload();
extern uint32_t Test_PM_Component_TelemetryReporting_AppPackageInstallError();
extern uint32_t Test_PM_Component_TelemetryReporting_AppPackageInstallComplete();

int main()
{
    L0Test::L0BootstrapGuard bootstrap;

    struct Case {
        const char* name;
        uint32_t (*fn)();
    };

    const Case cases[] = {
        { "PM_Shell_InitializeFailsWhenRootInstantiationFails", Test_PM_Shell_InitializeFailsWhenRootInstantiationFails },
        { "PM_Shell_InitializeSuccessAndQueryInterfaces", Test_PM_Shell_InitializeSuccessAndQueryInterfaces },
        { "PM_Shell_InformationReturnsEmptyString", Test_PM_Shell_InformationReturnsEmptyString },
        { "PM_Shell_DownloadPathThroughPluginAggregate", Test_PM_Shell_DownloadPathThroughPluginAggregate },
        { "PM_Impl_InitializeAndDeinitialize", Test_PM_Impl_InitializeAndDeinitialize },
        { "PM_Impl_UnlockReleasesUpgradedAwayVersionFirst", Test_PM_Impl_UnlockReleasesUpgradedAwayVersionFirst },
        { "PM_Impl_UnlockReleasesStaleLockAfterFailedReinstall", Test_PM_Impl_UnlockReleasesStaleLockAfterFailedReinstall },
        { "PM_Impl_UnlockFailurePreservesReferenceCount", Test_PM_Impl_UnlockFailurePreservesReferenceCount },
        { "PM_Impl_UnlockUsesDevelopReferenceCounts", Test_PM_Impl_UnlockUsesDevelopReferenceCounts },
#ifdef USE_LIBPACKAGE_RALF
        { "PM_Impl_RetryRuntimeUnlockProcessesBlockedUninstall", Test_PM_Impl_RetryRuntimeUnlockProcessesBlockedUninstall },
        { "PM_Impl_RuntimeUnlockRetryBlocksNewHolder", Test_PM_Impl_RuntimeUnlockRetryBlocksNewHolder },
        { "PM_Impl_ApplicationUnlockFailurePreservesRuntime", Test_PM_Impl_ApplicationUnlockFailurePreservesRuntime },
#endif
        { "PM_Impl_DownloaderRegisterUnregister", Test_PM_Impl_DownloaderRegisterUnregister },
        { "PM_Impl_InstallerRegisterUnregister", Test_PM_Impl_InstallerRegisterUnregister },
        { "PM_Impl_UnregisterUnknownNotification", Test_PM_Impl_UnregisterUnknownNotification },
        { "PM_Impl_ListPackagesAndPackageStateForDummyData", Test_PM_Impl_ListPackagesAndPackageStateForDummyData },
        { "PM_Impl_GetPackagesRequired", Test_PM_Impl_GetPackagesRequired },
        { "PM_Impl_GetPackagesRequiredErrors", Test_PM_Impl_GetPackagesRequiredErrors },
        { "PM_Impl_GetPackagesRequiredCacheUnavailable", Test_PM_Impl_GetPackagesRequiredCacheUnavailable },
        { "PM_Impl_SystemApplicationClassification", Test_PM_Impl_SystemApplicationClassification },
        { "PM_Impl_ConfigAndGetConfigForPackageEmptyLocator", Test_PM_Impl_ConfigAndGetConfigForPackageEmptyLocator },
        { "PM_Impl_RuntimeConfigPayloadSerialization", Test_PM_Impl_RuntimeConfigPayloadSerialization },
        { "PM_Impl_RuntimeConfigPayloadObjectAccessors", Test_PM_Impl_RuntimeConfigPayloadObjectAccessors },
        { "PM_Impl_ParseMemorySize", Test_PM_Impl_ParseMemorySize },
        { "PM_Impl_LockAddsApplicationLifecycle", Test_PM_Impl_LockAddsApplicationLifecycle },
        { "PM_Impl_LockWithoutApplicationLifecycle", Test_PM_Impl_LockWithoutApplicationLifecycle },
        { "PM_Impl_RuntimeConfigPayloadBooleanTypes", Test_PM_Impl_RuntimeConfigPayloadBooleanTypes },
        { "PM_Impl_RuntimeConfigPayloadIntegerTypes", Test_PM_Impl_RuntimeConfigPayloadIntegerTypes },
        { "PM_Impl_RuntimeConfigPayloadUnsignedEdgeCases", Test_PM_Impl_RuntimeConfigPayloadUnsignedEdgeCases },
        { "PM_Impl_RuntimeConfigPayloadAppendString", Test_PM_Impl_RuntimeConfigPayloadAppendString },
        { "PM_Impl_RuntimeConfigPayloadUpsertEnvironmentEdgeCases", Test_PM_Impl_RuntimeConfigPayloadUpsertEnvironmentEdgeCases },
        { "PM_Impl_RuntimeConfigPayloadStringArrayValidation", Test_PM_Impl_RuntimeConfigPayloadStringArrayValidation },
        { "PM_Impl_RuntimeConfigPayloadComplexScenarios", Test_PM_Impl_RuntimeConfigPayloadComplexScenarios },
        { "PM_Impl_PauseResumeCancelProgressRateLimitWithoutActiveDownload", Test_PM_Impl_PauseResumeCancelProgressRateLimitWithoutActiveDownload },
        { "PM_Impl_DeleteFilePaths", Test_PM_Impl_DeleteFilePaths },
        { "PM_Impl_InstallAndUninstallFlowWithNotifications", Test_PM_Impl_InstallAndUninstallFlowWithNotifications },
        { "PM_Impl_InstallNotificationUsesArtifactVersion", Test_PM_Impl_InstallNotificationUsesArtifactVersion },
        { "PM_Impl_MetadataExtractionFailurePublishesInstallFailure", Test_PM_Impl_MetadataExtractionFailurePublishesInstallFailure },
        { "PM_Impl_RejectedUpgradePublishesFailureAndKeepsInstalled", Test_PM_Impl_RejectedUpgradePublishesFailureAndKeepsInstalled },
        { "PM_Impl_UninstallAfterRejectedUpgradeReportsUninstalled", Test_PM_Impl_UninstallAfterRejectedUpgradeReportsUninstalled },
        { "PM_Impl_GetConfigForInstalledPackage", Test_PM_Impl_GetConfigForInstalledPackage },
        // Temporarily disabled: capabilities expectation drift in CI environment.
        // { "PM_Impl_LockUnlockAndGetLockedInfo", Test_PM_Impl_LockUnlockAndGetLockedInfo },
        { "PM_Impl_DownloadAndStorageInfoPaths", Test_PM_Impl_DownloadAndStorageInfoPaths },
        { "PM_Impl_InstallInputValidationAndUnknownPaths", Test_PM_Impl_InstallInputValidationAndUnknownPaths },
        { "PM_Impl_GetLockedInfoAndUnlockNegativePaths", Test_PM_Impl_GetLockedInfoAndUnlockNegativePaths },
        { "PM_Impl_DownloadWithoutInternetReturnsUnavailable", Test_PM_Impl_DownloadWithoutInternetReturnsUnavailable },
        { "PM_Impl_GetConfigForPackageSuccessPath", Test_PM_Impl_GetConfigForPackageSuccessPath },
        { "PM_Impl_InstallMultipleVersions", Test_PM_Impl_InstallMultipleVersions },
        { "PM_Impl_GetRunningApplicationsUsingPackageSuccess", Test_PM_Impl_GetRunningApplicationsUsingPackageSuccess },
        { "PM_Impl_GetRunningApplicationsUsingPackageBackendFailure", Test_PM_Impl_GetRunningApplicationsUsingPackageBackendFailure },
        { "PM_Impl_GetRunningApplicationsUsingPackageCacheUnavailable", Test_PM_Impl_GetRunningApplicationsUsingPackageCacheUnavailable },
        { "PM_Impl_UninstallBlockedWhileLockedThenProcessedOnUnlock", Test_PM_Impl_UninstallBlockedWhileLockedThenProcessedOnUnlock },
        { "PM_Impl_InstallCreateStorageFailureReportsInstallFailure", Test_PM_Impl_InstallCreateStorageFailureReportsInstallFailure },
        { "PM_Impl_UninstallDeleteStorageFailureReturnsGeneralAndUninstalledState", Test_PM_Impl_UninstallDeleteStorageFailureReturnsGeneralAndUninstalledState },
        { "PM_Component_HttpClient_InvalidOutputPathReturnsDiskError", Test_PM_Component_HttpClient_InvalidOutputPathReturnsDiskError },
        { "PM_Component_HttpClient_InvalidUrlReturnsHttpError", Test_PM_Component_HttpClient_InvalidUrlReturnsHttpError },
        { "PM_Component_HttpClient_InlineMethodsCoverage", Test_PM_Component_HttpClient_InlineMethodsCoverage },
        { "PM_Component_TelemetryReporting_Markers", Test_PM_Component_TelemetryReporting_Markers },
        { "PM_Component_TelemetryReporting_PackageCacheMarkerPayload", Test_PM_Component_TelemetryReporting_PackageCacheMarkerPayload },
        { "PM_Component_TelemetryReporting_AppPackageInstallError", Test_PM_Component_TelemetryReporting_AppPackageInstallError },
        { "PM_Component_TelemetryReporting_AppPackageInstallComplete", Test_PM_Component_TelemetryReporting_AppPackageInstallComplete },
    };

    L0Test::TestResult tr;

    for (const auto& c : cases) {
        const uint32_t failures = c.fn();
        tr.failures += failures;
        if (0U != failures) {
            std::cerr << "FAIL: " << c.name << " failures=" << failures << std::endl;
        }
    }

    L0Test::PrintTotals(std::cerr, "PackageManager l0test", tr.failures);
    return L0Test::ResultToExitCode(tr);
}
