# Design

## Context

See proposal.md (Why). Relevant current behaviour in `RuntimeManager/DobbySpecGenerator.cpp`:

- `generate()` parses `runtimeConfig.capabilities` once into `parsedCapabilities` (lower-cased names, `name=value` split) and passes them to `createRdkPlugins()` / `createEnvVars()`, but **not** to `createMounts()`.
- `getVpuEnabled()` returns `false` for `appType == "SYSTEM"`, Rialto-backed apps and VPU-blacklisted apps. Dobby then omits its platform-config VPU mounts, which is where `/tmp/rtrouted` currently lives.
- `createMounts()` already follows a "check `access(F_OK)` then `createBindMount()`" pattern for vendor mounts and `extraMounts`.

Related specs: `openspec/specs/RuntimeManager.spec.md` (spec generation, mounts), `RuntimeManager/RuntimeManager.md` (capability and mount documentation).

```
PackageManager ──capabilities "…,telemetry2.0,…"──▶ AppManager ──▶ LifecycleManager ──▶ RuntimeManager
                                                                                       │
                                     DobbySpecGenerator::generate()                    ▼
                                       parseCapabilities() ──▶ createMounts(config, runtimeConfig, parsedCapabilities)
                                                                   │ hasCapability("telemetry2.0")?
                                                                   │   yes + access("/tmp/rtrouted")==0 → append bind mount
                                                                   │   yes + missing                    → LOGWARN, skip
                                                                   ▼
                                                       spec["mounts"] ──▶ Dobby (VPU mounts added separately iff vpu.enable)
```

## Goals / Non-Goals

**Goals:**
- Telemetry socket reachable from any container whose package declares `telemetry2.0`, independent of VPU/GPU/display state.
- Zero behaviour change for apps without the capability.

**Non-Goals:**
- Deduplicating against Dobby's platform-config VPU mounts (Dobby merges those itself; see Risks).
- RALF (`RuntimeManager/ralf/`) launches.

## Decisions

1. **Gate on an explicit capability rather than on app type.** Mounting `/tmp/rtrouted` for every `SYSTEM` app would widen IPC exposure for apps that don't need it. A capability matches the existing `mapi`, `wan-lan`, `dial-app`, `extraMounts` model and is opt-in per package. *Alternative*: add to `vendorMounts` YAML — rejected, that applies to all apps.
2. **Pass `parsedCapabilities` into `createMounts()`.** Change the signature to `createMounts(config, runtimeConfig, capabilities)` (consistent with `createEnvVars`/`createRdkPlugins`) instead of re-parsing. *Alternative*: re-parse inside `createMounts` — rejected, duplicate work.
3. **Always add when capability present, irrespective of VPU state.** Keeps the result independent of each device's `/etc/dobby.json` content. *Alternative*: add only when `vpu.enable == false` — rejected; would silently break on platforms whose VPU section lacks rtrouted.
4. **Flags `MS_BIND | MS_NOSUID | MS_NODEV | MS_NOEXEC` (read-write).** `connect()` on a UNIX socket needs write permission; matches the existing Rialto socket mount.
5. **Constants.** Add `TELEMETRY2_CAPABILITY = "telemetry2.0"` and `RTROUTED_SOCKET_PATH = "/tmp/rtrouted"` in the anonymous namespace of `DobbySpecGenerator.cpp`. Capability names are already lower-cased by `parseCapabilities()`; `.` is not a separator so `telemetry2.0` parses as one token.
6. **Missing socket → warn and skip** (same as vendor mounts) so a late-starting broker never blocks app launch.

No JSON-RPC/COM API change. Example package capability string: `"capabilities": "dial-app,telemetry2.0"`. Resulting spec entry:

```json
{ "source": "/tmp/rtrouted", "destination": "/tmp/rtrouted", "type": "bind",
  "options": ["bind", "nosuid", "noexec", "nodev"] }
```

No CMake changes; feature is unconditional (not tied to `AIMANAGERS_TELEMETRY_METRICS_SUPPORT`, which governs the plugin's own metrics, not app access to T2).

## Risks / Trade-offs

- [Duplicate mount when VPU is enabled and Dobby's VPU section also mounts `/tmp/rtrouted`] → Same source/destination/bind; crun applies them sequentially with identical result. Verified on target during rollout (task 3.1).
- [Broker starts after app launch] → Mount skipped with warning; app must be relaunched (same contract as vendor mounts, documented).
- [Over-granting IPC to untrusted apps] → Opt-in per package; packaging/certification controls who may declare `telemetry2.0`.
- [`additionalconfig`/`spec` capability overlays may alter `mounts`] → Existing ordering unchanged; overlays still run after `createMounts()`.

## Migration Plan

Ship RuntimeManager; add `telemetry2.0` to package metadata of apps (notably system apps) that need T2. Rollback: revert RuntimeManager change; packages declaring the unknown capability are unaffected (unknown capabilities are ignored).
