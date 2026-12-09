## Purpose

Enforces lifecycle state timers for PAUSED and SUSPENDED states to prevent inactive applications from consuming system resources indefinitely, protecting platform stability.

## ADDED Requirements

### Requirement: Stop the lifecycle timer before releasing callback dependencies
ResourceMonitor SHALL set its scheduler-stopping flag under the timer mutex, release that mutex, and destroy/join the owned TimerType before releasing any callback-accessible plugin interfaces or state. Shutdown SHALL NOT wait for a pending lifecycle deadline, detach an active worker, or use the pinned R4 Revoke/Flush sequence to drain the scheduler.

#### Scenario: Shutdown races with cancellation and rearming
- **WHEN** cancellation/rearming overlaps shutdown while a lifecycle deadline remains pending
- **THEN** the timer worker is stopped and joined promptly, without waiting for that deadline
- **THEN** any in-flight callback completes before its dependencies are released

### Requirement: Immediately reject unsupported observed states
ResourceMonitor SHALL request immediate termination through AppManager when an interactive app is observed in PAUSED or SUSPENDED and a resolved instance snapshot does not support that observed state. It SHALL NOT arm the state's deadline or perform GPU enforcement before this rejection. `NOT_CONFIGURED` SHALL mean only ACTIVE is supported. `UNAVAILABLE` metadata SHALL retain the existing deadline fallback, not be treated as a resolved unsupported declaration. Supported states and non-app workloads SHALL retain their existing timers. AppStateTransitionManager and handling of already-observed HIBERNATED states SHALL remain unchanged.

#### Scenario: Unsupported observed PAUSED or SUSPENDED
- **WHEN** an interactive app enters PAUSED or SUSPENDED and the resolved snapshot excludes that state
- **THEN** ResourceMonitor requests termination immediately, without waiting for timeout or requesting another unsupported state
- **THEN** it clears the instance's pending deadlines and does not query GPU usage

#### Scenario: Entry evaluation becomes stale during metadata lookup
- **WHEN** the app reactivates, unloads or is replaced while metadata is being resolved
- **THEN** live-state and instance-generation checks discard the stale immediate-termination evaluation

#### Scenario: State support is unknown or workload is a non-app
- **WHEN** metadata is UNAVAILABLE or the workload is a recognized non-app
- **THEN** ResourceMonitor preserves the existing deadline-based policy rather than immediately rejecting entry

### Requirement: Enforce PAUSED state timeout
The system SHALL enforce a timeout for applications in the PAUSED state. When the timeout expires, the system SHALL check whether the application supports the SUSPENDED state. If supported, the system SHALL request a transition to SUSPENDED. If not supported, the system SHALL request termination of the application.

#### Scenario: PAUSED timer expires for app supporting SUSPENDED
- **WHEN** an application enters the PAUSED state
- **THEN** the system starts a timer for the configured `pausedToSuspendedTimeout` (default 60 seconds)
- **WHEN** the timer expires
- **THEN** the system queries the application's supported lifecycle states
- **THEN** if SUSPENDED is supported, the system requests a SUSPENDED transition via LifecycleManager

#### Scenario: PAUSED timer expires for app not supporting SUSPENDED
- **WHEN** an application enters the PAUSED state
- **THEN** the system starts a timer for the configured `pausedToSuspendedTimeout`
- **WHEN** the timer expires
- **THEN** the system queries the application's supported lifecycle states
- **THEN** if SUSPENDED is not supported, the system requests termination of the application via AppManager

#### Scenario: Application leaves PAUSED before timeout expires
- **WHEN** an application in PAUSED transitions to ACTIVE, SUSPENDED, HIBERNATED, or TERMINATED
- **THEN** the system cancels the PAUSED timer for that application

### Requirement: Enforce SUSPENDED GPU grace period
The system SHALL enforce a GPU grace period when an application enters the SUSPENDED state. During the grace period, the application SHALL have time to reduce its GPU memory usage. After the grace period expires, if a valid GPU measurement exceeds the configured threshold, the system SHALL request termination of the application. The global `configuration.root.maxGPUallowedInSuspended` SHALL be an unsigned integer in MiB, defaulting to 20. Conversion to bytes SHALL use 64-bit arithmetic. Usage equal to the allowance SHALL be permitted; an explicitly configured zero SHALL be valid.

#### Scenario: GPU query or parsing fails
- **WHEN** the SUSPENDED GPU grace deadline expires and per-container GPU telemetry is missing, malformed, or unavailable because the query fails
- **THEN** the system logs that GPU enforcement is skipped and continues the existing hibernation-support check
- **THEN** the system does not treat unknown usage as a zero measurement or request termination for a GPU violation without a valid measurement
- **THEN** the same expiry triggers the hibernation-support check, without an additional policy timer or telemetry retry

#### Scenario: GPU memory reduced below threshold within grace period
- **WHEN** an application enters the SUSPENDED state
- **THEN** the system starts a timer for `suspended_gpu_grace_period` (default 10 seconds)
- **WHEN** the timer expires
- **THEN** the system queries the application's GPU memory usage via RuntimeManager/Dobby
- **THEN** if GPU memory usage is at or below `maxGPUallowedInSuspended` (default 20 MiB), the system proceeds to hibernation condition checks

#### Scenario: GPU memory still above threshold after grace period
- **WHEN** an application enters the SUSPENDED state
- **THEN** the system starts a timer for `suspended_gpu_grace_period`
- **WHEN** the timer expires
- **THEN** the system queries the application's GPU memory usage
- **THEN** if GPU memory usage exceeds `maxGPUallowedInSuspended`, the system requests termination of the application via AppManager

### Requirement: Check hibernation conditions after SUSPENDED timeout
ResourceMonitor SHALL use the same SUSPENDED deadline (`suspended_gpu_grace_period`, default 10 seconds) for GPU enforcement and its existing hibernation-support evaluation. When no measured GPU violation triggers termination, ResourceMonitor SHALL check the instance's lifecycle snapshot for HIBERNATED support and request HIBERNATED through LifecycleManager if declared. If support is not declared, it SHALL retain the existing unsupported-state termination behavior. This narrow correction SHALL NOT add a separate hibernation timer, modify AppStateTransitionManager, or implement additional device/flash eligibility, memory-floor or CPU checks. Coordination with AppStateTransitionManager's existing device/flash checks and independent scheduler remains deferred; full HLA compliance is not claimed.

#### Scenario: Hibernation is declared and GPU enforcement does not terminate
- **WHEN** an application remains SUSPENDED at expiry and GPU usage is at or below the allowance, or GPU enforcement is skipped because telemetry is unavailable
- **THEN** ResourceMonitor checks HIBERNATED support in the instance's lifecycle snapshot
- **THEN** if declared, it requests HIBERNATED via LifecycleManager in the same expiry handler

#### Scenario: Application does not support hibernation
- **WHEN** the shared SUSPENDED deadline reaches the hibernation-support check
- **THEN** if HIBERNATED is not declared, ResourceMonitor retains the existing termination request through AppManager

### Requirement: Cancel SUSPENDED timer on state change
The system SHALL cancel the SUSPENDED timer when an application transitions out of the SUSPENDED state to ACTIVE, PAUSED, HIBERNATED, or TERMINATED.

#### Scenario: Application leaves SUSPENDED before timer expires
- **WHEN** an application in SUSPENDED transitions to ACTIVE, PAUSED, HIBERNATED, or TERMINATED
- **THEN** the system cancels the SUSPENDED timer for that application

### Requirement: Configure PAUSED timeout
The system SHALL provide a configurable global timeout for the PAUSED state, with a default value of 60 seconds.

#### Scenario: Default PAUSED timeout
- **WHEN** the system starts
- **THEN** the PAUSED timeout is set to 60 seconds unless explicitly configured otherwise

#### Scenario: Custom PAUSED timeout
- **WHEN** an administrator configures `pausedToSuspendedTimeout` in the ResourceMonitor configuration
- **THEN** the system uses the configured value for PAUSED timer enforcement

### Requirement: Handle lifecycle capability unavailability
The system SHALL treat applications with unavailable lifecycle capabilities as not supporting SUSPENDED or HIBERNATED. When a PAUSED timer expires for such an application, the system SHALL request termination.

#### Scenario: Lifecycle capabilities unavailable at PAUSED timeout
- **WHEN** the PAUSED timer expires for an application
- **THEN** if lifecycle capabilities are unavailable (status UNAVAILABLE from RDKEMW-28030)
- **THEN** the system requests termination of the application via AppManager

#### Scenario: Lifecycle capabilities unavailable at hibernation check
- **WHEN** the system checks hibernation conditions for a SUSPENDED application
- **THEN** if lifecycle capabilities are unavailable
- **THEN** the system treats the application as not supporting hibernation and requests termination

### Requirement: Identify non-app workloads for termination
The system SHALL identify non-app workloads (e.g., system services) using AppManager's `LoadedAppInfo.type` and request termination when their PAUSED timer expires, regardless of lifecycle capability support.

#### Scenario: Non-app workload PAUSED timer expires
- **WHEN** a non-app workload (e.g., system service) enters the PAUSED state
- **THEN** the system starts a PAUSED timer
- **WHEN** the timer expires
- **THEN** the system identifies the workload as a non-app via `LoadedAppInfo.type`
- **THEN** the system requests termination of the workload via AppManager

### Requirement: Subscribe to lifecycle state changes
ResourceMonitor SHALL subscribe to AppManager lifecycle state change events to determine when applications enter PAUSED or SUSPENDED states and when they transition out of these states.

#### Scenario: Application enters PAUSED
- **WHEN** ResourceMonitor receives a PAUSED state change notification from AppManager
- **THEN** ResourceMonitor starts a PAUSED timer for the application instance

#### Scenario: Application enters SUSPENDED
- **WHEN** ResourceMonitor receives a SUSPENDED state change notification from AppManager
- **THEN** ResourceMonitor starts a SUSPENDED timer (GPU grace period) for the application instance

#### Scenario: Application transitions away from PAUSED or SUSPENDED
- **WHEN** ResourceMonitor receives a state change notification indicating the application left PAUSED or SUSPENDED
- **THEN** ResourceMonitor cancels the corresponding timer for the application instance
