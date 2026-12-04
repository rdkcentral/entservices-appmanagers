## ADDED Requirements

### Requirement: RALF dependency discovery
The RALF backend SHALL return the deduplicated transitive set of packages required by an installed RALF package, excluding the package itself, as concrete `{id, version}` pairs.

#### Scenario: Package has transitive dependencies
- **WHEN** `PackagesRequired` is called for a RALF package whose dependencies have their own dependencies
- **THEN** every direct and transitive dependency is returned exactly once

#### Scenario: Package has no dependencies
- **WHEN** the package declares no dependencies
- **THEN** the backend returns success with an empty list

### Requirement: Version constraint resolution
The backend SHALL resolve each declared version constraint against installed versions using the same rules as RALF lock, and return the resolved version.

#### Scenario: Constraint satisfied by an installed version
- **WHEN** an installed version satisfies the declared range
- **THEN** that version is returned

#### Scenario: No installed version satisfies the constraint
- **WHEN** no installed version is within the range
- **THEN** the backend returns failure and `LaunchApp` is rejected

### Requirement: Cycles and unresolved dependencies
The backend SHALL return failure, with no partial results, for cyclic or unresolvable dependency graphs.

### Requirement: Launch preflight
`LaunchApp` SHALL reject a RALF app when any returned dependency is not `INSTALLED`, before queuing launch work.
