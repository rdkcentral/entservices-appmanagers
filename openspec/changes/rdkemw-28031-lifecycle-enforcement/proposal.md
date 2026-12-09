## Current correction scope

This revision covers ResourceMonitor's immediate rejection of unsupported observed PAUSED/SUSPENDED states, GPU allowance and best-effort telemetry handling on the existing SUSPENDED deadline. A resolved snapshot that excludes the observed state triggers immediate termination for an interactive app, without waiting for expiry. Unavailable metadata and non-app workloads retain existing timeout behavior. Supported states keep their timers. State and instance checks prevent stale metadata evaluations from terminating reactivated, unloaded or replaced instances. Keep `suspended_gpu_grace_period` (default 10 seconds) as the shared trigger for GPU enforcement and the existing hibernation-support check; do not add another timeout. Add the global `root.maxGPUallowedInSuspended` allowance (integer MiB, default 20, explicit zero valid). A failed GPU query/parsing operation skips GPU enforcement but continues the hibernation-support check without treating unknown usage as zero.

Do not modify or disable AppStateTransitionManager, change single-PAUSED ownership, add public APIs, or implement memory/CPU enforcement. Existing unsupported-hibernation termination behavior is retained for this narrow correction. The broader historical scope below is not an assertion that device/memory checks or scheduler replacement have been implemented. Ownership reconciliation and timing separation remain deferred.

## Why

The HLA defines lifecycle state timeouts (PAUSED→SUSPENDED after 60s, SUSPENDED→HIBERNATED after 15s with GPU grace period) to prevent inactive apps from consuming system resources indefinitely. Currently these timeouts are not enforced, so apps can remain in PAUSED or SUSPENDED states without releasing GPU memory or reducing memory usage, risking platform resource exhaustion.

## What Changes

ResourceMonitor will enforce lifecycle state timers using Thunder's timer framework:
- Subscribe to AppManager lifecycle state change events (`onAppLifecycleStateChanged`)
- Maintain per-app timers for PAUSED and SUSPENDED states using a single shared Thunder callback
- When PAUSED timer expires: check if app supports SUSPENDED (using RDKEMW-28030's lifecycle capabilities), request SUSPENDED transition via LifecycleManager if supported, or request termination via AppManager if not
- When app enters SUSPENDED: start GPU grace period timer (`suspended_gpu_grace_period`, default 10s), sample GPU memory via RuntimeManager/Dobby
- After grace period: if GPU memory still above `maxGPUallowedInSuspended` (default 20 MiB), request termination; if GPU released, check hibernation conditions (device support, app support, memory floor below `maxSuspendedSystemMemory`)
- If hibernation conditions not met after SUSPENDED timeout: request termination
- Add configuration for `paused_to_suspended_timeout` (default 60s) and `suspended_gpu_grace_period` (default 10s) in ResourceMonitor config
- Capture lifecycle capabilities per appInstanceId on first PAUSED/SUSPENDED entry and retain until unload

## Capabilities

### New Capabilities
- `lifecycle-enforcement`: Per-app timer enforcement for PAUSED and SUSPENDED lifecycle states, including GPU grace period and hibernation condition checks

### Modified Capabilities
None (no existing spec requirements change)

## Impact

- ResourceMonitor plugin: new timer thread or timer-based event loop, event subscription to AppManager
- Dependencies: AppManager (lifecycle events), LifecycleManager (state transitions), RuntimeManager/Dobby (GPU/memory stats)
- Configuration: new global setting for `pausedToSuspendedTimeout` in ResourceMonitor config
- No new external dependencies
- No breaking changes to existing APIs
