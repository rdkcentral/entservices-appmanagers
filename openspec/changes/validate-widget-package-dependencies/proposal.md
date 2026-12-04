## Why

LaunchApp checks that an application is installed, but should reject requests whose required packages are unavailable before queuing a launch. Expose dependency discovery through AppPackageManager and reuse the widget backend's authoritative runtime lookup.

## What Changes

- Add PackagesRequired(packageId, version, packages) to IPackageInstaller.
- Add a backend query returning resolved dependency ID/version pairs through IPackageImpl in eshelpers.
- Implement widget runtime discovery in libpackage-sky without locking or extracting packages.
- Validate exact dependency identities and INSTALLED states in AppPackageManager and LaunchApp.
- Update affected mocks, focused tests, and documentation.
- **BREAKING** Adding virtual interface methods requires rebuilding interfaces, generated stubs, backend providers, plugins, and consumers together.

## Capabilities

### New Capabilities
- widget-package-dependencies: Query the packages needed to launch an installed widget version.

### Modified Capabilities
- AppManager: Reject launch requests with unresolved or unavailable package dependencies.
- PackageManager: Expose dependency packages over COM-RPC and JSON-RPC.

## Impact

Affected repositories: entservices-apis, entservices-appmanagers, eshelpers, libpackage-sky, and the shared entservices-testframework mock. Related specifications: openspec/specs/AppManager.spec.md and PackageManager.spec.md. No new runtime dependencies or CMake options are needed; existing interfaces/stubs must be regenerated and rebuilt.

## Non-goals

RALF dependency graphs, version constraints, package installation, changes to preload behavior, and replacing lock-time validation are explicitly deferred. The RALF-only provider temporarily returns an empty dependency list with a warning so RALF launches are not blocked.
