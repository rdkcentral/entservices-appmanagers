## ADDED Requirements

### Requirement: RALF runtime preflight
The PackageDatabase-backed provider SHALL resolve a RALF application's required runtime from its registered runtime metadata and return the exact installed runtime `{id, version}` pair.

#### Scenario: Required runtime is installed
- **WHEN** `GetPackagesRequired` is called for a RALF application and its runtime package is installed
- **THEN** the exact runtime package ID and version are returned

#### Scenario: Required runtime is missing
- **WHEN** a RALF application's required runtime is not installed
- **THEN** `GetPackagesRequired` fails with an empty result and `LaunchApp` is rejected before launch work is queued

#### Scenario: No package runtime is required
- **WHEN** the RALF package is itself a runtime, is `application/system`, or uses a built-in runtime
- **THEN** the backend returns success with an empty list

### Requirement: Read-only preflight
`GetPackagesRequired` SHALL NOT call `PackageLock`, mount packages, or traverse RALF manifest-layer dependencies. The existing lock path remains responsible for those operations.
