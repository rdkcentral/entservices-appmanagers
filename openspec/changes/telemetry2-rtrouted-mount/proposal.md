# Proposal

## Why

Telemetry 2.0 clients reach the T2 daemon through the rbus/rtMessage broker socket `/tmp/rtrouted`. Today that socket is bind-mounted only by Dobby's platform config (`/etc/dobby.json`) under the VPU section, so it is present only when `vpu.enable` is true. `SYSTEM` apps (no window-manager display, no VPU/GPU), Rialto-backed apps and VPU-blacklisted apps never get it and cannot report telemetry.

## What Changes

- RuntimeManager recognises a new app capability `telemetry2.0` (case-insensitive, value ignored).
- When the capability is present, the generated Dobby spec adds a read-write bind mount `/tmp/rtrouted` → `/tmp/rtrouted` (`nosuid,nodev,noexec`), independent of app type, display, GPU or VPU state.
- If `/tmp/rtrouted` does not exist on the host at launch, the mount is skipped with a warning and the launch proceeds.
- Apps without the capability keep current behaviour (mount only via Dobby's VPU section, if configured).

## Capabilities

### New Capabilities

- `telemetry2-container-access`: Capability-driven exposure of the Telemetry 2.0 (rtrouted) IPC endpoint to Dobby containers.

### Modified Capabilities

None. Existing flat module documents (`openspec/specs/RuntimeManager.spec.md`) are not registered OpenSpec capabilities; it is updated as documentation only.

## Impact

- Affected module: RuntimeManager (`RuntimeManager/DobbySpecGenerator.cpp/.h`), docs `RuntimeManager/RuntimeManager.md`, `openspec/specs/RuntimeManager.spec.md`.
- Producers: package metadata must declare `telemetry2.0` for apps needing telemetry (no code change in PackageManager/AppManager/LifecycleManager; the capability string is already forwarded opaquely).
- Build: no new dependencies, CMake options or API/interface changes. No breaking changes.

## Non-goals

- Changing `/etc/dobby.json` or Dobby's VPU mount handling.
- RALF OCI generation path.
- Making the socket path configurable, or adding other telemetry env vars/mounts.
- Changing VPU/GPU enablement rules for `SYSTEM` apps.
