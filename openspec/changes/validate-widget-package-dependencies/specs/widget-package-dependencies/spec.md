## Overview

Query dependencies needed by an installed widget application version before launch.

## Capabilities

### ADDED Requirements

### Requirement: Resolve widget runtime packages
The backend SHALL resolve the declared widget runtime using its existing runtime selection and return the runtime package's exact installed ID and version, excluding the application itself. It SHALL NOT lock or extract packages.

#### Scenario: Missing runtime
- **WHEN** a widget requires a non-built-in runtime that cannot be resolved
- **THEN** the query fails without returning a successful partial dependency list.

#### Scenario: No package dependencies
- **WHEN** an application uses a built-in runtime without a selected package runtime, is application/system, or is itself a runtime
- **THEN** the query succeeds with a valid empty public iterator.

### Requirement: Reject launches with unavailable dependencies
LaunchApp SHALL fail before enqueueing when dependency discovery fails, returns a null iterator, or returns invalid identities or states other than INSTALLED.

#### Scenario: Unavailable dependency
- **WHEN** the required exact dependency ID/version is missing or not INSTALLED
- **THEN** LaunchApp fails and does not lock packages or request a lifecycle launch.

## Dependencies

Uses entservices-apis, eshelpers IPackageImpl, and libpackage-sky. No additional CMake options or library versions beyond coordinated interface compatibility are introduced.

## Interfaces

IPackageInstaller::PackagesRequired returns IPackageIterator; IPackageImpl::PackagesRequired returns resolved NameValues. Both accept packageId and version.

## Data Flow

LaunchApp -> PackageManager -> widget database -> PackageManager state validation -> LaunchApp queue.

## Integration

Keep existing ListPackages application selection and lock-time checks. Preload behavior is unchanged.

## Build

Regenerate Thunder stubs and API documentation, then rebuild all interface consumers and backend providers together.

## Constraints

RALF dependency discovery, transitive graphs, and version constraints are deferred. The separate RALF backend SHALL log a warning and return success with no dependencies, so RALF launches are not blocked until follow-up work.

## Testing

Test dependency-free queries, exact versions, missing/non-installed dependencies, backend errors, invalid inputs, and launch rejection before locking. Preserve existing successful launch tests.
