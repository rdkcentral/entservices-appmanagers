# Spec Delta

## Purpose

Lets containerized apps that declare the `telemetry2.0` capability reach the Telemetry 2.0 broker socket (`/tmp/rtrouted`) regardless of app type or graphics/VPU resources.

## ADDED Requirements

### Requirement: Telemetry 2.0 capability grants rtrouted socket access
When an app's runtime capabilities contain `telemetry2.0`, RuntimeManager SHALL include in the generated Dobby container spec a bind mount whose source and destination are both `/tmp/rtrouted`. The capability name SHALL be matched case-insensitively and any `=value` suffix SHALL be ignored.

#### Scenario: System app declares telemetry2.0
- **GIVEN** an app with app type `SYSTEM` and capabilities containing `telemetry2.0`
- **AND** `/tmp/rtrouted` exists on the host
- **WHEN** the app is launched
- **THEN** the generated spec `mounts` SHALL contain an entry with source `/tmp/rtrouted`, destination `/tmp/rtrouted` and type `bind`
- **AND** the spec SHALL still contain `"vpu":{"enable":false}` and no `gpu` section

#### Scenario: Capability name casing differs
- **WHEN** an app is launched with capability `Telemetry2.0`
- **THEN** the `/tmp/rtrouted` bind mount SHALL be present in the generated spec

#### Scenario: Interactive app with VPU enabled declares telemetry2.0
- **WHEN** an `INTERACTIVE` app with VPU enabled and capability `telemetry2.0` is launched
- **THEN** the generated spec SHALL contain the `/tmp/rtrouted` bind mount

### Requirement: rtrouted mount is writable but hardened
The `/tmp/rtrouted` bind mount SHALL NOT be read-only, so that the container can connect to the socket, and SHALL carry the `nosuid`, `nodev` and `noexec` options.

#### Scenario: Mount options
- **WHEN** the `/tmp/rtrouted` mount is generated
- **THEN** its options SHALL include `bind`, `nosuid`, `nodev` and `noexec`
- **AND** its options SHALL NOT include `ro`

### Requirement: Missing rtrouted socket does not block launch
If `/tmp/rtrouted` does not exist on the host when the spec is generated, RuntimeManager SHALL omit the mount, log a warning, and continue spec generation.

#### Scenario: Broker not running
- **GIVEN** `/tmp/rtrouted` does not exist on the host
- **WHEN** an app with capability `telemetry2.0` is launched
- **THEN** spec generation SHALL succeed without a `/tmp/rtrouted` mount
- **AND** a warning SHALL be logged identifying the missing path and app

### Requirement: No telemetry-driven mount without the capability
For apps whose capabilities do not contain `telemetry2.0`, RuntimeManager SHALL preserve existing mount-generation behavior and SHALL NOT add a mount on behalf of `telemetry2.0`.

#### Scenario: App without telemetry2.0
- **WHEN** an app without the `telemetry2.0` capability is launched
- **THEN** the generated spec `mounts` SHALL remain unchanged by this feature, including any existing vendorMounts or extraMounts entries
