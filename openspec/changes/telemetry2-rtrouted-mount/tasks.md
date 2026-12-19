# Tasks

## 1. RuntimeManager: telemetry2.0 → /tmp/rtrouted mount

- [x] 1.1 In `RuntimeManager/DobbySpecGenerator.h` (~line 65) change `createMounts(config, runtimeConfig)` to also take `const std::vector<std::pair<std::string, std::string>>& capabilities`; update the call in `DobbySpecGenerator::generate()` (`RuntimeManager/DobbySpecGenerator.cpp` ~line 380) to pass `parsedCapabilities`. Verify: RuntimeManager builds and existing L0/L1 RuntimeManager tests still pass. (~1h)
- [x] 1.2 In `RuntimeManager/DobbySpecGenerator.cpp` add anonymous-namespace constants `TELEMETRY2_CAPABILITY = "telemetry2.0"` and `RTROUTED_SOCKET_PATH = "/tmp/rtrouted"`; in `createMounts()` (~line 613, after vendor mounts, before `extraMounts`) append `createBindMount(RTROUTED_SOCKET_PATH, RTROUTED_SOCKET_PATH, MS_BIND | MS_NOSUID | MS_NODEV | MS_NOEXEC)` when `hasCapability(capabilities, TELEMETRY2_CAPABILITY)` and `access(F_OK)==0`, else `LOGWARN` with path and appId. Acceptance: all requirements in `specs/telemetry2-container-access/spec.md`. Depends on 1.1. (~1h)
- [x] 1.3 Add L1 tests in `Tests/L1Tests/tests/test_RunTimeManager.cpp` modelled on `RunCreateExtraMountsFromCapabilities` (~line 1074): (a) `SYSTEM` app + `Telemetry2.0` with `/tmp/rtrouted` present → spec contains the mount with `nosuid,nodev,noexec`, no `ro`, and `"vpu":{"enable":false}`; (b) capability present, path absent → launch succeeds, no mount; (c) no capability → no mount. Create/remove `/tmp/rtrouted` in the test only if it did not already exist. Verify: new tests fail before 1.2 and pass after. Depends on 1.2. (~2h)
  - Implemented as `RunTelemetry2CapabilityMountsRtrouted` (end-to-end case a); cases b/c and option checks live in the L0 test (1.4) to avoid duplication.
- [x] 1.4 Add L0 component test `Test_DobbySpecGenerator_Telemetry2CapabilityAddsRtroutedMount` in `Tests/L0Tests/RuntimeManager/RuntimeManager_ComponentTests.cpp` (next to `Test_DobbySpecGenerator_GetVpuEnabledReturnsFalseForSystemApp`, ~line 2154) and register it in `Tests/L0Tests/RuntimeManager/RuntimeManagerTest.cpp` (extern ~line 308, table ~line 516). Verify: L0 RuntimeManager suite passes. Depends on 1.2. (~1.5h)
- [x] 1.5 Document the `telemetry2.0` capability (purpose, mount, options, missing-socket behaviour, independence from VPU) in `RuntimeManager/RuntimeManager.md` near the `extraMounts`/vendor-mount section (~line 36), add a mounts/constraints note to `openspec/specs/RuntimeManager.spec.md`, and add an entry to `RuntimeManager/CHANGELOG.md`.
  - CHANGELOG skipped: it has no versioned entries yet and entries are tied to version bumps at release time. Verify: docs reviewed; `openspec validate telemetry2-rtrouted-mount --strict` passes. (~1h)

## 2. Package metadata

- [ ] 2.1 Identify system apps (and any others) that emit Telemetry 2.0 events and raise packaging tickets to add `telemetry2.0` to their capabilities. Verify: list of apps and ticket IDs recorded in the PR description. (~1h)

## 3. Integration verification

- [ ] 3.1 On a target device, launch (a) a `SYSTEM` app with `telemetry2.0` and (b) an `INTERACTIVE` VPU-enabled app with `telemetry2.0`; inspect `/tmp/generatedSpec.json` (debug build) and confirm `/tmp/rtrouted` is mounted, the container starts (no duplicate-mount failure in case b), and a T2 marker from the app reaches the T2 daemon. Depends on 1.2, 2.1. (~2h)

## Workflow follow-up

- Archive the change with `/opsx:archive` after merge to promote `telemetry2-container-access` into `openspec/specs/`.
