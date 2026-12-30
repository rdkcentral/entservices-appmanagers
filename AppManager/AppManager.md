# AppManager Plugin Documentation

> Primary API for Application Management in RDK Infrastructure

## 1. High-Level Purpose & Architecture

### Role in ENT / RDK Infrastructure

The **AppManager** plugin serves as the primary entry point for application management operations in the RDK ecosystem. It provides a unified JSON-RPC API that orchestrates:

- Application launching and lifecycle control
- Package installation status queries
- Application data management
- Lifecycle state change notifications

### Responsibilities

- **Application Orchestration**: Coordinate app launch, close, terminate, and kill operations
- **Package Integration**: Query installed packages and manage package locks
- **Storage Management**: Clear application data via AppStorageManager
- **State Tracking**: Maintain application state information via `AppInfoManager`
- **Event Propagation**: Notify clients of lifecycle state changes, installations, and unloads

### Interacting Subsystems

| Subsystem | Interaction Type | Purpose |
|-----------|-----------------|---------|
| LifecycleManager | COM-RPC | Delegate lifecycle operations (spawn, state changes, unload, kill) |
| PackageManager | COM-RPC | Lock/unlock packages, query installed apps |
| AppStorageManager | COM-RPC | Clear application storage |
| PersistentStore | COM-RPC | Store/retrieve application properties |

### What It Does NOT Do

- Does not directly manage OCI containers (delegated to RuntimeManager)
- Does not handle package downloads (delegated to PackageManager/DownloadManager)
- Does not manage display/window creation (delegated to RDKWindowManager)

---

## 2. Architectural Overview

### Major Components

```mermaid
graph TB
    subgraph "AppManager Plugin"
        Shell[AppManager<br/>JSON-RPC Shell]
        Impl[AppManagerImplementation<br/>Business Logic]
        LIC[LifecycleInterfaceConnector<br/>LCM Bridge]
        AIM[AppInfoManager<br/>State Registry]
        AI[AppInfo<br/>App State Object]
    end

    subgraph "External Plugins"
        LCM[LifecycleManager]
        PKG[PackageManager]
        ASM[AppStorageManager]
        PS[PersistentStore]
    end

    Shell --> Impl
    Impl --> LIC
    Impl --> AIM
    AIM --> AI
    LIC --> LCM
    Impl --> PKG
    Impl --> ASM
    Impl --> PS
```

### Component Interactions

1. **AppManager (Shell)**: Receives JSON-RPC requests and dispatches to implementation
2. **AppManagerImplementation**: Core business logic, manages worker thread for async operations
3. **LifecycleInterfaceConnector**: Bridge to LifecycleManager for lifecycle operations
4. **AppInfoManager**: Thread-safe singleton registry for all loaded application state
5. **AppInfo**: Individual application state container

`LifecycleInterfaceConnector` processes lifecycle callbacks on one worker thread. `AppManagerImplementation::dispatchEvent()` then queues outgoing notifications in FIFO order for a single worker-pool job to drain. Callbacks execute outside the queue lock, so notifications remain asynchronous while `INITIALIZING → PAUSED` is delivered before a subsequent `PAUSED → ACTIVE` for the same instance. Ordering starts at LifecycleManager's own ordered dispatch queue; these queues do not impose an order on genuinely concurrent producers before they enqueue.

---

## 3. Code Organization (Folder & File-Level)

### Directory Structure

```
AppManager/
├── AppManager.cpp              # Plugin shell implementation
├── AppManager.h                # Plugin shell header
├── AppManagerImplementation.cpp # Core business logic
├── AppManagerImplementation.h   # Implementation header
├── AppInfo.cpp                 # Application state class
├── AppInfo.h                   # AppInfo header
├── AppInfoManager.cpp          # Thread-safe state registry
├── AppInfoManager.h            # AppInfoManager header
├── AppManagerTypes.h           # Type definitions and enums
├── LifecycleInterfaceConnector.cpp # LCM bridge
├── LifecycleInterfaceConnector.h   # LCM bridge header
├── AppManagerTelemetryReporting.cpp # Telemetry utilities
├── AppManagerTelemetryReporting.h   # Telemetry header
├── Module.cpp                  # Plugin module registration
├── Module.h                    # Module header
├── CMakeLists.txt             # Build configuration
├── AppManager.config          # Plugin configuration
└── AppManager.conf.in         # Configuration template
```

### File-by-File Breakdown

#### AppManager.h / AppManager.cpp

**Purpose**: JSON-RPC shell plugin that exposes the AppManager API to external clients.

**Key Elements**:
- Implements `PluginHost::IPlugin` and `PluginHost::JSONRPC`
- Contains `Notification` inner class for event handling
- Aggregates `Exchange::IAppManager` interface to implementation

```cpp
// From AppManager.h (lines 32-35)
class AppManager: public PluginHost::IPlugin, public PluginHost::JSONRPC
{
    // ...
    BEGIN_INTERFACE_MAP(AppManager)
    INTERFACE_ENTRY(PluginHost::IPlugin)
    INTERFACE_ENTRY(PluginHost::IDispatcher)
    INTERFACE_AGGREGATE(Exchange::IAppManager, mAppManagerImpl)
    END_INTERFACE_MAP
```

#### AppManagerImplementation.h / AppManagerImplementation.cpp

**Purpose**: Core business logic implementing `Exchange::IAppManager` and `Exchange::IConfiguration`.

**Key Types**:
- `ApplicationType`: UNKNOWN, INTERACTIVE, SYSTEM
- `CurrentAction`: NONE, LAUNCH, PRELOAD, SUSPEND, RESUME, CLOSE, TERMINATE, HIBERNATE, KILL
- `CurrentActionError`: Error codes for operations
- `AppManagerRequest`: Request structure for worker thread queue

**Key Methods**:
```cpp
Core::hresult LaunchApp(const string& appId, const string& intent, const string& launchArgs);
Core::hresult CloseApp(const string& appId);
Core::hresult TerminateApp(const string& appId);
Core::hresult KillApp(const string& appId);
Core::hresult GetLoadedApps(Exchange::IAppManager::ILoadedAppInfoIterator*& appData);
Core::hresult PreloadApp(const string& appId, const string& intent, const string& launchArgs, string& error);
Core::hresult GetInstalledApps(string& apps);
Core::hresult ClearAppData(const string& appId);
Core::hresult ClearAllAppData();
```

**`GetLoadedApps` ordering**: the returned iterator is ordered by when each app was last
ACTIVE, most recently active first. Apps that have never been ACTIVE are returned last,
ordered by `appId`. Callers that need least-recently-used semantics (for example
VictimSelector) can rely on this ordering instead of a per-app recency field.

#### AppInfo.h / AppInfo.cpp

**Purpose**: Encapsulates runtime state for a single loaded application.

**Key Members**:
| Member | Type | Description |
|--------|------|-------------|
| `mAppInstanceId` | `std::string` | Unique instance identifier |
| `mActiveSessionId` | `std::string` | Active session ID |
| `mPackageInfo` | `AppManagerTypes::PackageInfo` | Package metadata |
| `mAppNewState` | `Exchange::IAppManager::AppLifecycleState` | Latest app lifecycle state |
| `mTargetAppState` | `Exchange::IAppManager::AppLifecycleState` | Target state requested by current action |
| `mAppOldState` | `Exchange::IAppManager::AppLifecycleState` | Previous app lifecycle state |
| `mAppLifecycleState` | `Exchange::ILifecycleManager::LifecycleState` | LifecycleManager-reported state |
| `mLastActiveStateChangeTime` | `timespec` | Timestamp of last active-state change |
| `mCurrentAction` | `AppManagerTypes::CurrentAction` | Current in-flight action |
| `mCurrentActionTime` | `time_t` | Time when current action started |

#### AppInfoManager.h / AppInfoManager.cpp

**Purpose**: Thread-safe singleton registry for all `AppInfo` entries.

**Key Features**:
- Copy-update-swap strategy for multi-field updates
- Lock-free callbacks for deadlock prevention
- Convenience field getters/setters

```cpp
// Usage patterns from AppInfoManager.h (lines 37-55)
// Single-field read:
std::string id = AppInfoManager::getInstance().getAppInstanceId(appId);

// Multi-field atomic read:
AppInfo snap;
if (AppInfoManager::getInstance().get(appId, snap)) { ... }

// Multi-field update (insert-or-update):
AppInfoManager::getInstance().upsert(appId, [&](AppInfo& a) {
    a.setAppInstanceId(instanceId);
    a.setTargetAppState(state);
});
```

#### LifecycleInterfaceConnector.h / LifecycleInterfaceConnector.cpp

**Purpose**: Bridge between AppManager and LifecycleManager for lifecycle operations.

For launch requests with an intent, all supplied `launchArgs` are ignored, including debugger flags, custom environment entries and encoded launch parameters. The intent is forwarded unchanged and the lifecycle launch receives empty launch arguments. Preload retains its existing launch-argument behavior.

The launch configuration crosses manager boundaries as a flat, opaque JSON string. AppManager parses the package payload to set `unpackedPath`; for launch requests it upserts the strings from `launchArgs.env` (format `{"env":["NAME=VALUE", ...]}`) into the `envVariables` JSON array, so a launchArgs value overrides a package value with the same name; preload requests keep the existing behavior of appending them. A launch that carries an intent does not apply `launchArgs.env` (intent and launchArgs are exclusive). It then reserializes the payload without dropping unknown properties. LifecycleManager subsequently upserts `FIREBOLT_ENDPOINT` and `TARGET_STATE` and passes the payload to RuntimeManager. In non-RALF builds, RuntimeManager injects `envVariables` into the container. The RALF path only consumes selected entries for permission handling and does not support arbitrary custom environment-variable propagation. If `launchArgs.env` is not an array of strings, or (for launch requests) contains an entry that is not a valid `NAME=VALUE`, the request is rejected asynchronously with `APP_ERROR_INVALID_PARAM` via `onAppLifecycleStateChanged` and no container is spawned. Percent-encoded `launchArgs` are decoded before this validation. If the app is already loaded, the event reports its unchanged current state (`oldState` == `newState`) and the running app, its record and its package lock are left intact.

**Key Methods**:
```cpp
Core::hresult launch(const string& appId, const string& intent, const string& launchArgs,
                     std::string& runtimeConfigPayload);
Core::hresult preLoadApp(const string& appId, const string& intent, const string& launchArgs,
                         std::string& runtimeConfigPayload, string& error);
Core::hresult closeApp(const string& appId);
Core::hresult terminateApp(const string& appId);
Core::hresult killApp(const string& appId);
Core::hresult sendIntent(const string& appId, const string& intent);
```

---

## 4. Class & Interface Documentation

### AppCrashed telemetry

`ENTS_INFO_RDKAMAppCrashed` reports unexpected application termination for
troubleshooting. It contains exactly these event fields:

| Field | Type | Meaning |
|-------|------|---------|
| `appId` | string | Crashed application's ID |
| `appVersion` | string | Running package version captured from package metadata before cleanup |
| `lifecycleState` | string | `ACTIVE` for foreground; `INACTIVE` for PAUSED, SUSPENDED, or HIBERNATED |

Reporting is triggered by an `UNLOADED` lifecycle notification carrying
`unexpectedTermination`. It uses the state before unloading, not `UNLOADED`.
LifecycleManager marks unexpected-termination cleanup transitions from the
start of cleanup. AppManager retains the first transition's old state for that
app instance, so ACTIVE-to-PAUSED-to-TERMINATING-to-UNLOADED cleanup reports ACTIVE
rather than losing the crash to the final TERMINATING state.
Startup failures, intentional termination, duplicate notifications, and
notifications for a stale app instance do not publish this marker.

AppManager submits the event via `TelemetryMetrics.PublishEvent(..., false)`.
It is enabled whenever telemetry support is built in and does not require
`APP_MANAGER_OBSERVABILITY_VERBOSE`. AppManager performs no RFC lookup.
Missing package identity/version or an unavailable telemetry service causes
reporting to be skipped with a warning; publication failures do not affect crash
notifications or cleanup.

This replaces the previous AppCrashed payload containing `appInstanceId` and
`crashReason` with the fields above.

### AppLaunchError telemetry

`ENTS_INFO_RDKAMAppLaunchError` reports an application launch failure by direct
publication via `TelemetryMetrics.PublishEvent(..., false)`. It contains:

| Field | Type | Meaning |
|-------|------|---------|
| `appId` | string | Application ID |
| `appVersion` | string | Requested package version, falling back to package metadata |
| `initialState` | string | State before launch: `COLD`, `HIBERNATED`, `SUSPENDED`, or `PAUSED` |
| `appType` | string | `INTERACTIVE_APP`, `SYSTEM_APP`, or `HOME_APP` |
| `errorCode` | integer | Numeric `Exchange::IAppManager::AppErrorReason` |
| `fireboltIntent` | string | Firebolt intent supplied with the launch request |

`HOME_APP` is identified by the `home-app` token in the package runtime-config
capabilities, matching RuntimeManager's capability check. The event is enabled
by default and does not require `APP_MANAGER_OBSERVABILITY_VERBOSE`; the RFC
check remains in TelemetryMetrics only. Preload failures are excluded because
they do not represent a failure to reach the ACTIVE lifecycle state.

`errorCode` uses the numeric `AppErrorReason` values: `APP_ERROR_UNKNOWN` (1),
`APP_ERROR_STATE_TIMEOUT` (2), `APP_ERROR_ABORT` (3),
`APP_ERROR_INVALID_PARAM` (4), `APP_ERROR_CREATE_DISPLAY` (5),
`APP_ERROR_DOBBY_SPEC` (6), `APP_ERROR_NOT_INSTALLED` (7), and
`APP_ERROR_PACKAGE_LOCK` (8). When package context is unavailable, the event
is still sent with the unavailable string field(s) empty and a warning logged.
Unexpected termination produces a launch-abort marker only if the current
launch has not reached ACTIVE. A retained launch action after a successful
launch does not turn a subsequent crash into a launch failure.

### AppLaunchComplete telemetry

`ENTS_INFO_RDKAMAppLaunchComplete` reports successful transition to ACTIVE.
It contains exactly these fields:

| Field | Type | Meaning |
|-------|------|---------|
| `appId` | string | Application ID |
| `appVersion` | string | Package version from package metadata |
| `initialState` | string | State before launch: `COLD`, `HIBERNATED`, `SUSPENDED`, or `PAUSED` |
| `appType` | string | `INTERACTIVE_APP`, `SYSTEM_APP`, or `HOME_APP` |
| `totalLaunchTime` | integer | Milliseconds from launch start to ACTIVE |

Cold launches report `initialState=COLD`; launches from a preloaded/inactive app
report its prior `PAUSED`, `SUSPENDED`, or `HIBERNATED` state. `HOME_APP` is
identified by the `home-app` runtime-config capability. The timer starts before
package locking. This marker is published with
`TelemetryMetrics.PublishEvent(..., false)`, so it is enabled by default and
does not require the verbose RFC. Existing `AppLaunchTime` reporting is unchanged.

### AppPreloadComplete telemetry

`ENTS_INFO_RDKAMAppPreloadComplete` reports successful preloading from an
unloaded state to PAUSED. It contains exactly these fields:

| Field | Type | Meaning |
|-------|------|---------|
| `appId` | string | Application ID |
| `appVersion` | string | Package version from package metadata |
| `appType` | string | `INTERACTIVE_APP`, `SYSTEM_APP`, or `HOME_APP` |
| `totalPreloadTime` | integer | Milliseconds from preload start to PAUSED |

`HOME_APP` is identified by the `home-app` token in runtime-config
capabilities. The event is published via `TelemetryMetrics.PublishEvent(...,
false)`, so it is enabled by default and does not require the verbose RFC.
Missing package version/type or an invalid elapsed time skips the event with a
warning. Existing `AppLaunchTime` reporting is unchanged.

### AppCloseComplete telemetry

`ENTS_INFO_RDKAMAppCloseComplete` reports the total time taken to close an app.
It contains exactly these fields:

| Field | Type | Meaning |
|-------|------|---------|
| `appId` | string | Application ID |
| `appVersion` | string | Package version from package metadata |
| `totalCloseTime` | integer | Milliseconds from the close request to completion |
| `closeType` | string | `DEACTIVATE` or `TERMINATE` or `KILL` (see below) |

- `CloseApp` does not close the app; it moves it to the inactive state. Once
  the app is confirmed inactive, the event is reported as `DEACTIVATE`.
- `TerminateApp` / `KillApp` report `TERMINATE` / `KILL` when the app reaches `UNLOADED`.
- Failed or timed-out closes, closes taken over by terminate/kill, and apps without a
  package version are not reported. `CLOSE` is not emitted because `CloseApp` never exits the app.

The event is submitted via `TelemetryMetrics.PublishEvent(..., true)`, so it is
published only when the `APP_MANAGER_OBSERVABILITY_VERBOSE` RFC is enabled; the
RFC check is performed by TelemetryMetrics only. The existing `AppCloseTime`
marker is unchanged.

### AppCloseError telemetry

`ENTS_INFO_RDKAMAppCloseError` reports a failure while closing, terminating,
killing, or cleaning up after closing an app. It contains exactly these fields:

| Field | Type | Meaning |
|-------|------|---------|
| `appId` | string | Application ID |
| `appVersion` | string | Package version from package metadata (empty, with a warning, if the app is no longer tracked) |
| `closeType` | string | `DEACTIVATE` (close targeting SUSPENDED/HIBERNATED, i.e. inactive), `CLOSE`, `TERMINATE`, or `KILL` |
| `errorCode` | integer | `CurrentActionError`: 1 `ERROR_INVALID_PARAMS`, 2 `ERROR_INTERNAL`, 4 `ERROR_PACKAGE_UNLOCK`, 9 `ERROR_UNLOAD_APP`, 10 `ERROR_KILL_APP`, 11 `ERROR_SET_TARGET_APP_STATE` |

`closeType` follows the app's outstanding close/terminate/kill action, so a
package-unlock failure during terminate cleanup is reported as `TERMINATE`.
Successful close requests do not emit this error marker. An actual cleanup
failure can still emit it after the app has reached its terminal state.
Other error codes are not reported. The event is submitted via
`TelemetryMetrics.PublishEvent(..., false)`; it is enabled by default and
independent of `APP_MANAGER_OBSERVABILITY_VERBOSE`. Publication failures are
logged and do not affect close handling.

### Exchange::IAppManager Interface

The primary interface implemented by AppManagerImplementation:

```cpp
// Key interface methods
Core::hresult Register(Exchange::IAppManager::INotification *notification);
Core::hresult Unregister(Exchange::IAppManager::INotification *notification);
Core::hresult LaunchApp(const string& appId, const string& intent, const string& launchArgs);
Core::hresult CloseApp(const string& appId);
Core::hresult TerminateApp(const string& appId);
Core::hresult KillApp(const string& appId);
Core::hresult GetLoadedApps(Exchange::IAppManager::ILoadedAppInfoIterator*& appData);
Core::hresult SendIntent(const string& appId, const string& intent);
Core::hresult PreloadApp(const string& appId, const string& intent, const string& launchArgs, string& error);
Core::hresult GetAppProperty(const string& appId, const string& key, string& value);
Core::hresult SetAppProperty(const string& appId, const string& key, const string& value);
Core::hresult GetInstalledApps(string& apps);
Core::hresult IsInstalled(const string& appId, bool& installed);
Core::hresult ClearAppData(const string& appId);
Core::hresult ClearAllAppData();
```

### INotification Interface

Event notification interface for clients:

```cpp
class INotification {
    void OnAppInstalled(const string& appId, const string& version);
    void OnAppUninstalled(const string& appId);
    void OnAppLifecycleStateChanged(const string& appId, const string& appInstanceId,
                                    AppLifecycleState newState, AppLifecycleState oldState,
                                    AppErrorReason errorReason);
    void OnAppLaunchRequest(const string& appId, const string& intent, const string& source);
    void OnAppUnloaded(const string& appId, const string& appInstanceId);
};
```

### AppLifecycleState Enumeration

```cpp
enum AppLifecycleState {
    INITIALIZING,   // App is loading/initializing
    PAUSED,         // App is paused (background)
    ACTIVE,         // App is active (foreground)
    SUSPENDED,      // App is suspended (low memory state)
    HIBERNATED,     // App state saved to disk
    TERMINATING,    // App is shutting down
    UNLOADED        // App is unloaded from memory
};
```

### Class Relationships

```mermaid
classDiagram
    class AppManager {
        -PluginHost::IShell* mCurrentService
        -Exchange::IAppManager* mAppManagerImpl
        -Notification mAppManagerNotification
        +Initialize(IShell* service)
        +Deinitialize(IShell* service)
    }

    class AppManagerImplementation {
        -LifecycleInterfaceConnector* mLifecycleInterfaceConnector
        -Exchange::IStore2* mPersistentStoreRemoteStoreObject
        -Exchange::IPackageHandler* mPackageManagerHandlerObject
        -Exchange::IAppStorageManager* mStorageManagerRemoteObject
        -std::thread mAppManagerWorkerThread
        +LaunchApp()
        +CloseApp()
        +TerminateApp()
        +KillApp()
    }

    class AppInfoManager {
        -Core::CriticalSection mLock
        -std::map~string,AppInfo~ mMap
        +getInstance() AppInfoManager
        +get(appId, outInfo) bool
        +update(appId, updater) bool
        +upsert(appId, updater)
    }

    class AppInfo {
        -string mAppInstanceId
        -PackageInfo mPackageInfo
        -AppLifecycleState mAppNewState
        -CurrentAction mCurrentAction
        +getAppInstanceId() string
        +setAppInstanceId(id)
    }

    class LifecycleInterfaceConnector {
        -Exchange::ILifecycleManager* mLifecycleManagerRemoteObject
        +launch()
        +closeApp()
        +terminateApp()
    }

    AppManager --> AppManagerImplementation : aggregates
    AppManagerImplementation --> LifecycleInterfaceConnector : uses
    AppManagerImplementation --> AppInfoManager : uses
    AppInfoManager --> AppInfo : contains
```

---

## 5. Configuration & Build Integration

### Plugin Configuration (AppManager.config)

```cmake
set (autostart ${PLUGIN_APP_MANAGER_AUTOSTART})
set (preconditions Platform)
set (callsign "org.rdk.AppManager")

map()
   key(root)
   map()
       kv(mode ${PLUGIN_APP_MANAGER_MODE})
       kv(locator lib${PLUGIN_IMPLEMENTATION}.so)
   end()
end()
ans(configuration)
```

### CMake Build Options

| Option | Description | Default |
|--------|-------------|---------|
| `PLUGIN_APP_MANAGER_MODE` | Execution mode (Off/Local/Container) | Off |
| `PLUGIN_APP_MANAGER_AUTOSTART` | Auto-start on Thunder boot | false |
| `PLUGIN_APP_MANAGER_STARTUPORDER` | Plugin startup order | "" |
| `PLUGIN_APP_MANAGER_EXTRA_LIBRARIES` | Additional link libraries | "" |

### Build Targets

- `${NAMESPACE}AppManager` - Shell plugin library
- `${NAMESPACE}AppManagerImplementation` - Implementation library

---

## 6. Internal Workflows & Execution Flow

### Plugin Initialization

```mermaid
sequenceDiagram
    participant Thunder as WPEFramework
    participant Shell as AppManager
    participant Impl as AppManagerImplementation
    participant LIC as LifecycleInterfaceConnector

    Thunder->>Shell: Initialize(IShell*)
    Shell->>Impl: Instantiate via COM-RPC
    Shell->>Impl: Configure(IShell*)
    Impl->>Impl: createPersistentStoreRemoteStoreObject()
    Impl->>Impl: createPackageManagerObject()
    Impl->>Impl: createStorageManagerRemoteObject()
    Impl->>LIC: new LifecycleInterfaceConnector(service)
    LIC->>LIC: createLifecycleManagerRemoteObject()
    Impl->>Impl: Start AppManagerWorkerThread
    Shell-->>Thunder: "" (success)
```

### Application Launch Flow

```mermaid
sequenceDiagram
    participant Client
    participant Shell as AppManager
    participant Impl as Implementation
    participant AIM as AppInfoManager
    participant LIC as LifecycleConnector
    participant LCM as LifecycleManager

    Client->>Shell: LaunchApp(appId, intent, launchArgs)
    Shell->>Impl: LaunchApp(appId, intent, launchArgs)
    Impl->>Impl: packageLock(appId)
    Impl->>AIM: upsert(appId, setCurrentAction=LAUNCH)
    Impl->>Impl: Set unpackedPath and preserve unknown JSON properties
    Impl->>LIC: launch(appId, intent, launchArgs, runtimeConfigPayload)
    LIC->>LCM: SpawnApp(appId, intent, ACTIVE, runtimeConfigPayload)
    LCM-->>LIC: appInstanceId
    LIC->>AIM: setAppInstanceId(appId, appInstanceId)
    LIC-->>Impl: Core::ERROR_NONE
    Impl-->>Shell: Core::ERROR_NONE
    Shell-->>Client: Success response
    
    Note over LCM: App starts running...
    
    LCM->>LIC: OnAppLifecycleStateChanged
    LIC->>Impl: handleOnAppLifecycleStateChanged
    Impl->>Shell: Event: OnAppLifecycleStateChanged
    Shell->>Client: Event notification
```

### Application Close Flow

```mermaid
sequenceDiagram
    participant Client
    participant Impl as AppManagerImplementation
    participant AIM as AppInfoManager
    participant LIC as LifecycleConnector
    participant LCM as LifecycleManager

    Client->>Impl: CloseApp(appId)
    Impl->>AIM: getAppInstanceId(appId)
    AIM-->>Impl: appInstanceId
    Impl->>AIM: update(appId, setCurrentAction=CLOSE)
    Impl->>LIC: closeApp(appId)
    LIC->>LCM: SetTargetAppState(appInstanceId, PAUSED)
    LCM-->>LIC: success
    LIC-->>Impl: Core::ERROR_NONE
    Impl-->>Client: Success
```

### Worker Thread Processing

The `AppManagerWorkerThread` processes requests asynchronously:

```mermaid
flowchart TD
    A[Wait on mAppRequestListCV] --> B{Request Available?}
    B -->|No| A
    B -->|Yes| C[Pop Request from mAppRequestList]
    C --> D{Request Type?}
    D -->|LAUNCH| E[Process Launch]
    D -->|PRELOAD| F[Process Preload]
    D -->|CLOSE| G[Process Close]
    D -->|TERMINATE| H[Process Terminate]
    D -->|KILL| I[Process Kill]
    E --> A
    F --> A
    G --> A
    H --> A
    I --> A
```

---

## 7. Diagrams & Visual Aids

### State Transition Diagram (AppLifecycleState)

```mermaid
stateDiagram-v2
    [*] --> INITIALIZING: LaunchApp
    INITIALIZING --> PAUSED: Initialized
    INITIALIZING --> ACTIVE: Initialized (foreground)
    PAUSED --> ACTIVE: Resume
    ACTIVE --> PAUSED: Pause
    PAUSED --> SUSPENDED: Suspend
    SUSPENDED --> PAUSED: Resume
    PAUSED --> HIBERNATED: Hibernate
    HIBERNATED --> PAUSED: Wake
    PAUSED --> TERMINATING: Close/Terminate
    ACTIVE --> TERMINATING: Close/Terminate
    SUSPENDED --> TERMINATING: Terminate
    HIBERNATED --> TERMINATING: Terminate
    TERMINATING --> UNLOADED: Terminated
    UNLOADED --> [*]
```

### Component Deployment

```mermaid
graph LR
    subgraph "Thunder Process"
        Shell[libWPEFrameworkAppManager.so]
    end

    subgraph "Plugin Process (if Mode=Local)"
        Impl[libWPEFrameworkAppManagerImplementation.so]
    end

    Shell -.->|COM-RPC| Impl
```

---

## 8. Testing & Quality Analysis

The repository contains L0 implementation, lifecycle, component, telemetry, `AppInfo`, and `AppInfoManager` tests under [Tests/L0Tests/AppManager](../Tests/L0Tests/AppManager), with additional L1 and L2 coverage. Recommended additions are cross-service failure ordering, duplicate concurrent actions, shutdown with queued work, and explicit coverage for the optional ResourceMonitor build.

The exact retry and ordering guarantees of remote services are defined outside this folder by the generated exchange interfaces and deployment integration.

### Existing Tests

Located in `Tests/L1Tests/tests/test_AppManager.cpp`:

| Test Category | Description |
|---------------|-------------|
| Launch Tests | Verify app launch with various parameters |
| Close Tests | Verify graceful app closure |
| Terminate Tests | Verify forced termination |
| Kill Tests | Verify immediate kill |
| Property Tests | Verify get/set app properties |
| Installation Tests | Verify installed app queries |
| Storage Tests | Verify clear data operations |

### Test Coverage Gaps

Based on code analysis, the following areas may need additional coverage:

1. **Error Handling**: Edge cases for package lock failures
2. **Concurrent Operations**: Multiple simultaneous launch/close requests
3. **Notification Delivery**: Event ordering and delivery guarantees
4. **Worker Thread**: Thread synchronization and shutdown scenarios

### Suggested Test Cases

```cpp
// Test concurrent launch attempts for same app
TEST(AppManagerTest, ConcurrentLaunchSameApp) {
    // Should serialize or reject duplicate launches
}

// Test launch with invalid package
TEST(AppManagerTest, LaunchNonExistentPackage) {
    // Should return appropriate error code
}

// Test notification delivery order
TEST(AppManagerTest, NotificationOrder) {
    // State changes should be delivered in order
}
```

## 9. Beginner-to-Expert Teaching Mode

**Must know first:** AppManager is an orchestration layer. Learn the difference between the Thunder plugin wrapper, `AppManagerImplementation`, application metadata, lifecycle states, and asynchronous notifications.

**Advanced path:** trace a launch through `LifecycleInterfaceConnector`, LifecycleManager, RuntimeManager, package locking, metadata updates, and the optional ResourceMonitor reconciliation path.

---
