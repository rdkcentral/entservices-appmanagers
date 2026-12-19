# PackageManager Plugin Documentation

> Package Download, Installation, and Management for RDK Infrastructure

## 1. High-Level Purpose & Architecture

### Role in ENT / RDK Infrastructure

The **PackageManager** plugin provides comprehensive package management capabilities including downloading, installing, locking, and uninstalling application packages. It serves as the central authority for package state and metadata.

### Responsibilities

- **Package Download**: Download packages via HTTP with retry and rate limiting
- **Package Installation**: Install packages with signature verification and metadata extraction
- **Package Locking**: Lock packages during app execution to prevent modification
- **Package State Management**: Track installation state for all packages
- **Runtime Configuration**: Create and return a flat, opaque JSON payload for the launch pipeline; array-valued metadata remains JSON arrays and unknown properties are preserved by later enrichers

### Interacting Subsystems

| Subsystem | Interaction Type | Purpose |
|-----------|-----------------|---------|
| AppManager | COM-RPC (inbound) | Lock/unlock packages, list installed apps |
| PreinstallManager | COM-RPC (inbound) | Install pre-loaded packages |
| AppStorageManager | COM-RPC (outbound) | Manage package storage |

### What It Does NOT Do

- Does not manage application lifecycle (handled by LifecycleManager)
- Does not run containers (handled by RuntimeManager)
- Does not manage application-specific data (handled by AppStorageManager)

### Required package query

`IPackageInstaller::GetPackagesRequired(packageId, packages)` returns
the resolved dependency packages for the installed version of a package.
Like `Config` and `PackageState`, it takes no version: AppPackageManager looks
up the installed version itself and queries the backend for that exact version.
The widget backend currently declares only a runtime companion, resolved using
libpackage-sky's existing database runtime selection. The query does not mount,
extract, or lock packages. Its results exclude the requested application.

AppPackageManager checks the root and each exact dependency ID/version against
its cache and requires `INSTALLED`. Success returns a list (`std::vector<Package>`),
which is empty when no package dependencies are needed. Missing requirements,
backend failures, invalid dependency metadata, or non-installed dependencies
fail and leave the list empty (never a partial list). At most 32 entries are
returned (`@restrict:32`). HTML can use the device's built-in
runtime when no package runtime is selected; system applications and runtime
packages require no runtime companion.

RALF dependency graphs and version constraints are explicitly deferred. The
separate RALF-only provider logs a warning and returns an empty dependency list,
so preflight does not block RALF launches until discovery is implemented.
Existing lock-time dependency validation is retained.

This interface addition requires coordinated regeneration of Thunder stubs
and rebuilding of entservices-apis, eshelpers, libpackage-sky, plugins, consumers,
and mocks. No new CMake option or runtime library dependency is introduced.

### RALF package boundary

The plugin delegates package verification, persistence, and package-content
mounting to its linked `libPackage` implementation. A RALF-capable provider
uses the same persistent repository slot as widgets, `<packages.storageDir>/<appId>/package.wgt`;
the filename does not imply ZIP content. The provider detects the format from
package bytes and returns its RALF package-root manifest in the
`ralfPkgPath` property of the JSON runtime-config payload when the package is locked.

RALF packages are registered in the same `PackageDatabase` as widgets after
their signed metadata has been read. This makes installed identity, version,
runtime discovery, metadata, digest, and DIAL membership use the shared package
lookup. For a RALF lock, the provider resolves dependency IDs across that
database and checks each declared version constraint before locking. A RALF
dependency uses libralf's verified mount/extraction path; a ZIP dependency uses
the existing verified widget extraction cache and remains pinned until the
last RALF lock is released. Both become ordered rootfs layers in the same
runtime manifest. ZIP dependencies receive a role/executable layer config
derived from their verified widget metadata. RALF layers use their signed RDK
auxiliary config, with missing package role, entry point, arguments, and
permissions filled from signed RALF metadata. Cyclic and unresolvable
dependencies fail the whole lock and release prior layers.
App secrets and credentials-manager material are kept out of the generic
`envVariables` array in the JSON runtime-config payload; the package provider writes them into a
restricted per-lock metadata file for RuntimeManager to consume.

The shared persistent filename is a single active slot, not two independent
installations. Both ZIP-to-RALF and RALF-to-ZIP upgrades verify and stage the
new bytes before committing an atomic rename, then replace the shared database
record without deleting the package directory or its settings and data.
Installed-package lookups then use only the new format. A previously locked
RALF image keeps its old mount; a locked ZIP app/runtime keeps its verified
extraction pinned until final unlock. RALF locks also pin ZIP dependency
layers independently of the active package record. As in legacy appserviced, a verified replacement with the same
ID **and version** is also allowed without comparing old and new formats.
Existing locks retain their original mounted or extracted content until unlock;
later locks after release use the newly installed format. Update detection for
running apps compares version strings only: a same-version replacement does
not itself trigger a restart, even if the package format or bytes changed.
Widget-only launch still follows the original database and Dobby-spec path;
this mixed-layer bridge does not convert a widget into a RALF application.
The provider combines ZIP and RALF DIAL descriptors from `PackageDatabase`
for both the `dial` and unfiltered installed-configuration views. RALF package
MD5 values are calculated from the committed `package.wgt` artifact and flow
through the existing `ListPackages` digest field.

`PackageManagerImplementation` forwards that field without changing the
existing lock/unlock API. An empty `ralfPkgPath` continues to identify the
legacy widget path; a non-empty value is consumed by a RuntimeManager built
with `RALF_PACKAGE_SUPPORT=ON`. RuntimeManager cleans up only its per-instance
overlay, while package-root mount lifetime remains owned by the normal
PackageManager lock/unlock lifecycle. Thus enabling RALF launch support does
not change widget storage names or lock semantics.

`USE_LIBPACKAGE_RALF` is not the RALF format-support switch. It enables the
generic `libPackage` backend's extra runtime-companion lock behavior. Keep it
disabled for the Sky `libPackage` backend, which resolves that dependency as
part of its own lock operation.

---

## 2. Architectural Overview

### Major Components

```mermaid
graph TB
    subgraph "PackageManager Plugin"
        Impl[PackageManagerImplementation]
        DL[IPackageDownloader<br/>Download Interface]
        INS[IPackageInstaller<br/>Install Interface]
        HDL[IPackageHandler<br/>Lock Interface]
        HTTP[HttpClient<br/>HTTP Operations]
        State[StateMap<br/>Package States]
    end

    subgraph "External"
        ASM[AppStorageManager]
        FS[FileSystem]
        Net[Network]
    end

    Impl --> DL
    Impl --> INS
    Impl --> HDL
    Impl --> HTTP
    Impl --> State
    HTTP --> Net
    Impl --> ASM
    Impl --> FS
```

### AppPackageInstallError Telemetry

PackageManager publishes `ENTS_INFO_RDKAMAppPackageInstallError` when an install or uninstall operation fails. The event is enabled by default and includes:

| Field | Type | Description |
|-------|------|-------------|
| `metricContext` | string | Opaque package identity in `packageId:version` format |
| `errorTelemetry` | string | Hierarchical error category |

| Category | Value | Description |
|----------|-------|-------------|
| Signature | `SIGNATURE_INVALID` | Package signature verification failed |
| Version | `VERSION_MISMATCH` | Package version mismatch |
| Version | `VERSION_NOT_FOUND` | Requested version is not available |
| Metadata | `METADATA_INVALID` | Package metadata is invalid or corrupted |
| Storage | `STORAGE_WRITE_ERROR` | Unable to persist package data to storage |
| Uninstall | `UNINSTALL_FAILED` | Generic uninstall failure with no specific reason |
| Uninstall | `UNINSTALL_SIGNATURE_INVALID` | Signature verification failed during uninstall |
| Uninstall | `UNINSTALL_VERSION_MISMATCH` | Package version mismatch during uninstall |
| Uninstall | `UNINSTALL_METADATA_INVALID` | Invalid metadata encountered during uninstall |
| Uninstall | `UNINSTALL_STORAGE_CLEANUP_FAILED` | Storage cleanup failed after package removal |
| Uninstall | `UNINSTALL_VERSION_NOT_FOUND` | Requested version was not found during uninstall |

Unclassified install failures are logged and skipped. The current package-manager result interface does not distinguish an install `VERSION_NOT_FOUND` or an uninstall `UNINSTALL_METADATA_INVALID` result; generic uninstall failures use `UNINSTALL_FAILED`.

### AppPackageInstallComplete Telemetry

PackageManager publishes `ENTS_INFO_RDKAMAppPackageInstallComplete` after a successful package install. It measures the install operation from the start of PackageManager's `Install` call through package installation and metadata/state updates; download time is not included. Firmware-preinstalled packages use the same event if they go through this install flow. The event is published only when `APP_MANAGER_OBSERVABILITY_VERBOSE` is enabled.

| Field | Type | Description |
|-------|------|-------------|
| `metricContext` | string | Opaque package identity in `packageId:version` format |
| `packageSize` | integer | Package file size in bytes |
| `appId` | string | Package ID verified against package metadata |
| `version` | string | Package version verified against package metadata |
| `installTime` | integer | Install duration in milliseconds |

### High-Level Package Workflow

The following diagram combines download and installation phases for orientation. `DOWNLOADING` and `DOWNLOADED` are download workflow labels, not values from the `IPackageInstaller::InstallState` enum documented below.

```mermaid
stateDiagram-v2
    [*] --> UNINSTALLED
    UNINSTALLED --> DOWNLOADING: Download()
    DOWNLOADING --> DOWNLOADED: Download Complete
    DOWNLOADED --> INSTALLING: Install()
    INSTALLING --> INSTALLED: Install Complete
    INSTALLING --> INSTALL_FAILURE: Install Failed
    INSTALLED --> LOCKED: Lock()
    LOCKED --> INSTALLED: Unlock()
    INSTALLED --> UNINSTALLING: Uninstall()
    UNINSTALLING --> UNINSTALLED: Uninstall Complete
    UNINSTALLING --> UNINSTALL_BLOCKED: Uninstall Blocked
    UNINSTALLING --> UNINSTALL_FAILURE: Uninstall Failed

    DOWNLOADING --> UNINSTALLED: Download Failed
```

Installation derives the version from the package artifact and does not wait for
running-package locks. Package states are keyed internally by `(packageId, version)`
while public APIs remain versionless. After a successful upgrade, the previously
installed version is marked `UNINSTALLED` and the new version is `INSTALLED`.
`ListPackages()` retains the version records; installed-app queries include only
the installed version. Launch locks the current installed version, while unlock
releases the applicable version-specific lock. Running-widget pathway handling
remains unchanged; no separate running-package snapshots are maintained here.

Lock counts follow develop's per-version reference counting: each lock increments
that version's count, each unlock decrements it, and the final reference releases
the backend lock. The versionless unlock adapter releases the version that was
upgraded away from first (the one a running app still holds), otherwise the only
locked version. Locking is not restricted by other versions' locks, as in develop.

Uninstall deferral follows develop: the selected installed version's lock count
controls whether uninstall waits. Installation itself does not enter
`INSTALLATION_BLOCKED` or queue a retry for unlock.

Initialization and installation failure handling follow the supplied develop
implementation. Backend inventory entries are cached as installed without an
additional current-artifact selection policy. The attempted version is marked
`INSTALL_FAILURE` on backend rejection; the previous version is retired only
after overall installation success. This API adaptation does not add separate
initialization or post-commit rollback policies.

---

## 3. Code Organization (Folder & File-Level)

### Directory Structure

```
PackageManager/
├── PackageManager.cpp              # Plugin shell (if separate)
├── PackageManager.h                # Shell header
├── PackageManagerImplementation.cpp # Core implementation
├── PackageManagerImplementation.h   # Implementation header
├── HttpClient.cpp                  # HTTP download client
├── HttpClient.h                    # HttpClient header
├── PackageManagerTelemetryReporting.cpp # Telemetry
├── PackageManagerTelemetryReporting.h   # Telemetry header
├── Module.cpp                      # Plugin module
├── Module.h                        # Module header
├── cmake/                          # CMake modules
├── CMakeLists.txt                  # Build configuration
├── PackageManager.conf.in          # Configuration template
└── PackageManager.md               # Original documentation
```

### File-by-File Breakdown

#### PackageManagerImplementation.h / PackageManagerImplementation.cpp

**Purpose**: Core package management implementing three interfaces.

**Key Interfaces**:
- `Exchange::IPackageDownloader` - Download management
- `Exchange::IPackageInstaller` - Installation management
- `Exchange::IPackageHandler` - Lock/unlock management

**Key Types**:
`State` fields:

| Field | Type | Description |
|-------|------|-------------|
| `installState` | `InstallState` | Current package installation state |
| `mLockCount` | `uint32_t` | Number of active locks |
| `runtimeConfigPayload` | `string` | Flat opaque JSON payload created from package runtime metadata |
| `gatewayMetadataPath` | `string` | Path to gateway metadata |
| `unpackedPath` | `string` | Path to unpacked package contents |
| `failReason` | `FailReason` | Last failure reason |
| `additionalLocks` | `std::list<AdditionalLock>` | Additional lock records |
| `runtimeType` | `string` | Runtime type associated with package |
| `runtimeApp` | `std::pair<std::string, std::string>` | Runtime app tuple information |

`DownloadInfo` fields:

| Field | Type | Description |
|-------|------|-------------|
| `id` | `string` | Download identifier |
| `url` | `string` | Source URL |
| `priority` | `bool` | Priority queue flag |
| `retries` | `uint8_t` | Retry attempt limit |
| `rateLimit` | `long` | Download rate limit |
| `fileLocator` | `string` | Destination file locator/path |
| `cancel` | `bool` | Cancellation flag |

**Key Methods**:
```cpp
// IPackageDownloader
Core::hresult Download(const string& url, const Options& options, DownloadId& downloadId);
Core::hresult Pause(const string& downloadId);
Core::hresult Resume(const string& downloadId);
Core::hresult Cancel(const string& downloadId);
Core::hresult Delete(const string& fileLocator);
Core::hresult Progress(const string& downloadId, ProgressInfo& progress);

// IPackageInstaller
Core::hresult Install(const string& packageId,
                      IKeyValueIterator* additionalMetadata,
                      const string& fileLocator, FailReason& failReason);
Core::hresult Uninstall(const string& packageId, string& errorReason);
Core::hresult ListPackages(IPackageIterator*& packages);
Core::hresult GetPackagesRequired(const string& packageId,
                               IPackageIterator*& packages);
Core::hresult Config(const string& packageId,
                     string& runtimeConfigPayload);
Core::hresult PackageState(const string& packageId,
                           InstallState& state);

// IPackageHandler
Core::hresult Lock(const string& packageId, LockReason lockReason, 
                   uint32_t& lockId,
                   string& unpackedPath, string& runtimeConfigPayload,
                   ILockIterator*& appMetadata);
Core::hresult Unlock(const string& packageId);
Core::hresult GetLockedInfo(const string& packageId,
                            string& unpackedPath, string& runtimeConfigPayload,
                            string& gatewayMetadataPath, bool& locked);
```

#### HttpClient.h / HttpClient.cpp

**Purpose**: HTTP client for package downloads with progress reporting.

**Key Features**:
- Resumable downloads
- Progress callbacks
- Rate limiting support
- Retry logic

---

## 4. Class & Interface Documentation

### Exchange::IPackageDownloader Interface

```cpp
interface IPackageDownloader {
    enum Reason {
        NONE = 0,
        DISK_PERSISTENCE_FAILURE,
        DOWNLOAD_FAILURE,
        CANCELLED
    };

    // Options fields are documented in table format below.

    interface INotification {
        void OnDownloadComplete(const string& downloadId, const string& fileLocator,
                               Reason reason);
        void OnDownloadProgress(const string& downloadId, uint32_t percent);
    };

    hresult Download(const string& url, const Options& options, string& downloadId);
    hresult Pause(const string& downloadId);
    hresult Resume(const string& downloadId);
    hresult Cancel(const string& downloadId);
    hresult Delete(const string& fileLocator);
    hresult Progress(const string& downloadId, ProgressInfo& progress);
    hresult Register(INotification* notification);
    hresult Unregister(INotification* notification);
};
```

### Exchange::IPackageInstaller Interface

```cpp
interface IPackageInstaller {
    enum InstallState {
        UNINSTALLED = 0,
        INSTALLING,
        INSTALLATION_BLOCKED,
        INSTALL_FAILURE,
        INSTALLED,
        UNINSTALLING,
        UNINSTALL_FAILURE,
        UNINSTALL_BLOCKED
    };

    enum FailReason {
        NONE = 0,
        SIGNATURE_VERIFICATION_FAILED,
        PACKAGE_MISMATCH,
        INVALID_METADATA,
        PERSISTENCE_FAILURE,
        VERSION_NOT_FOUND
    };

    // Package fields are documented in table format below.

    interface INotification {
        void OnAppInstallationStatus(const string& jsonResponse);
    };

    hresult Install(const string& packageId,
                    IKeyValueIterator* metadata, const string& fileLocator,
                    FailReason& failReason);
    hresult Uninstall(const string& packageId, string& errorReason);
    hresult ListPackages(IPackageIterator*& packages);
    hresult Config(const string& packageId,
                   string& runtimeConfigPayload);
    hresult PackageState(const string& packageId,
                         InstallState& state);
    hresult Register(INotification* notification);
    hresult Unregister(INotification* notification);
};
```

`IPackageDownloader::Options` fields:

| Field | Type | Description |
|-------|------|-------------|
| `priority` | `bool` | Indicates whether to enqueue as priority download |
| `retries` | `uint8_t` | Number of retry attempts |
| `rateLimit` | `uint64_t` | Maximum download rate |

`IPackageInstaller::Package` fields:

| Field | Type | Description |
|-------|------|-------------|
| `id` | `string` | Package identifier |
| `version` | `string` | Package version |
| `state` | `InstallState` | Current install state |

### Exchange::IPackageHandler Interface

```cpp
interface IPackageHandler {
    enum LockReason {
        RUNNING = 0,
        PRELOADED,
        SYSTEM
    };

    hresult Lock(const string& packageId,
                 LockReason reason, uint32_t& lockId,
                 string& unpackedPath, string& runtimeConfigPayload,
                 ILockIterator*& metadata);
    hresult Unlock(const string& packageId);
    hresult GetLockedInfo(const string& packageId,
                          string& unpackedPath, string& runtimeConfigPayload,
                          string& gatewayMetadataPath, bool& locked);
};
```

### Class Relationships

```mermaid
classDiagram
    class PackageManagerImplementation {
        -StateMap mStateMap
        -DownloadQueue mDownloadQueue
        -std::thread mDownloadThread
        -HttpClient mHttpClient
        +Download()
        +Install()
        +Uninstall()
        +Lock()
        +Unlock()
    }

    class State {
        +InstallState installState
        +uint32_t lockCount
        +string runtimeConfigPayload
        +string unpackedPath
    }

    class DownloadInfo {
        +string id
        +string url
        +bool priority
        +uint8_t retries
    }

    class HttpClient {
        +download()
        +pause()
        +resume()
        +cancel()
    }

    PackageManagerImplementation --> State
    PackageManagerImplementation --> DownloadInfo
    PackageManagerImplementation --> HttpClient
```

---

## 5. Configuration & Build Integration

### CMake Build Options

| Option | Description | Default |
|--------|-------------|---------|
| `PLUGIN_PACKAGE_MANAGER_MODE` | Execution mode | Off |
| `PLUGIN_PACKAGE_MANAGER_AUTOSTART` | Auto-start | false |

### Configuration Parameters

The implementation defines `downloadDir` as its package-download configuration key. No checked-in `PackageManager.config` exists in this workspace, and the source does not define `maxConcurrentDownloads`, `defaultRetries`, or `defaultRateLimit` as PackageManager configuration parameters.

---

## 6. Internal Workflows & Execution Flow

### Package Installation Flow

```mermaid
sequenceDiagram
    participant Client
    participant PKG as PackageManager
    participant FS as FileSystem
    participant Verify as Signature Verifier

    Client->>PKG: Install(packageId, fileLocator)
    PKG->>FS: Extract package
    FS-->>PKG: Extracted path
    PKG->>Verify: Verify signature
    Verify-->>PKG: Valid
    PKG->>PKG: Parse metadata
    PKG->>PKG: Update StateMap
    PKG-->>Client: Success

    Note over PKG: State = INSTALLED
```

### Package Lock Flow

```mermaid
sequenceDiagram
    participant AM as AppManager
    participant PKG as PackageManager
    participant State as StateMap

    AM->>PKG: Lock(packageId, RUNNING)
    PKG->>State: Get state
    State-->>PKG: state
    PKG->>PKG: Increment lockCount
    PKG->>PKG: Generate lockId
    PKG-->>AM: lockId, unpackedPath, opaque JSON payload
```

**Application lifecycle metadata.** On the first lock of a RALF package, PackageManager reads the package list that libpackage reports in `ralfPkgPath`, then reads the metadata file of the package whose `id` matches the locked package. If that metadata defines `configuration["urn:rdk:config:application-lifecycle"]` as an object, PackageManager copies it unchanged, including unknown members, into the payload as `applicationLifecycle`:

```json
{"ralfPkgPath":"/tmp/com.example.app_1.0.0_metadata.json",
 "applicationLifecycle":{"supportedNonActiveStates":["paused","suspended"],"maxSuspendedSystemMemory":"16M","maxTimeToSuspendMemoryState":10}}
```

The member is omitted in these cases, each of which logs a warning without changing the lock result:
- the block is absent;
- the package is not a RALF package;
- the metadata cannot be read or does not match the package.

`Lock` and `GetLockedInfo` return the same payload. ResourceMonitor uses this member to report lifecycle capabilities.

### Download Queue Processing

```mermaid
flowchart TD
    A[Download Thread Start] --> B{Queue Empty?}
    B -->|Yes| C[Wait on CV]
    C --> B
    B -->|No| D{Priority Queue?}
    D -->|Yes| E[Pop Priority]
    D -->|No| F[Pop Regular]
    E --> G[Start Download]
    F --> G
    G --> H{Success?}
    H -->|Yes| I[Notify Complete]
    H -->|No| J{Retries Left?}
    J -->|Yes| K[Re-queue]
    J -->|No| L[Notify Failed]
    I --> B
    K --> B
    L --> B
```

---

## 7. Diagrams & Visual Aids

### Package State Diagram

```mermaid
stateDiagram-v2
    [*] --> UNINSTALLED
    UNINSTALLED --> INSTALLING: Install()
    INSTALLING --> INSTALLED: Success
    INSTALLING --> INSTALL_FAILURE: Error
    INSTALLED --> UNINSTALLING: Uninstall()
    UNINSTALLING --> UNINSTALLED: Success
    UNINSTALLING --> UNINSTALL_FAILURE: Error
    UNINSTALLING --> UNINSTALL_BLOCKED: Blocked
    INSTALL_FAILURE --> UNINSTALLED: Cleanup
    INSTALLED --> INSTALLED: Lock/Unlock
```

### Component Integration

```mermaid
graph LR
    subgraph "PackageManager"
        DL[Downloader]
        INS[Installer]
        HDL[Handler]
    end

    subgraph "Consumers"
        AM[AppManager]
        PM[PreinstallManager]
    end

    subgraph "Storage"
        FS[FileSystem]
        ASM[AppStorageManager]
    end

    AM --> HDL
    AM --> INS
    PM --> INS
    DL --> FS
    INS --> FS
    INS --> ASM
```

---

## 8. Testing & Quality Analysis

### Existing Tests

Located in `Tests/L1Tests/tests/test_PackageManager.cpp`:

| Test Category | Description |
|---------------|-------------|
| Download Tests | HTTP download with various options |
| Install Tests | Package installation and verification |
| Uninstall Tests | Package removal |
| Lock/Unlock Tests | Package locking mechanism |
| State Tests | State transitions |

### Test Coverage Gaps

1. **Concurrent Downloads**: Multiple simultaneous downloads
2. **Rate Limiting**: Download rate limit enforcement
3. **Signature Verification**: Various signature scenarios
4. **Lock Contention**: Multiple lock requests

---

## 9. Beginner-to-Expert Teaching Mode

**Must know first:** package state includes versions, locks, runtime metadata, and storage paths, not only installed/uninstalled status.

**Advanced path:** trace download-to-install state transitions, inspect lock accounting and blocked operations, then compare RALF and non-RALF builds and cache initialization modes.
