## Why

`validate-widget-package-dependencies` made `LaunchApp` verify that an app's package dependencies are installed, but only for widget packages. The RALF provider in libpackage-sky currently logs a warning and returns an empty dependency list, so RALF launches get no preflight validation.

## What Changes

- Implement `IPackageImpl::PackagesRequired` in the RALF provider (`libpackage-sky/RALF/PackageImpl.cpp`) by reading dependencies from RALF package metadata.
- Resolve transitive dependencies, deduplicate them, and detect cycles.
- Add version-constraint matching so a dependency is satisfied by an installed version within its declared range, not only an exact version.
- Map RALF package types (layers, runtimes) to the dependency model used by the PackageManager wrapper.
- Define behavior when widget and RALF backends are both present.
- Add RALF cases to `IPackageImplDummy`, PackageManager L0 tests and AppManager L0 tests.

## Capabilities

### New Capabilities
- `ralf-package-dependencies`: dependency discovery and constraint validation for RALF packages during `LaunchApp` preflight.

### Modified Capabilities
- `widget-package-dependencies`: the wrapper and `LaunchApp` loop change from exact-version matching to constraint-aware matching and support multiple dependencies.

## Impact

- libpackage-sky `RALF/PackageImpl.*`.
- `PackageManager/PackageManagerImplementation.cpp` wrapper and `AppManager/AppManagerImplementation.cpp` preflight.
- L0 mocks and tests.
- Possible interface change if constraints must be returned to callers; this would require a coordinated ABI rebuild.

## Out of Scope

Package installation, `PreloadApp` behavior, and replacing lock-time validation.
