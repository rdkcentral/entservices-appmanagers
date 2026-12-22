## Why

`validate-widget-package-dependencies` made `LaunchApp` verify that an app's required runtime is installed, but RALF package metadata is rejected by the PackageDatabase-backed libpackage provider before the existing runtime lookup. As a result, RALF launches do not get the same runtime-availability preflight.

## What Changes

- Let RALF application metadata use the existing `PackageDatabase::findRuntime` lookup.
- Return the exact installed runtime package ID/version, or fail when a required runtime is unavailable.
- Preserve existing no-runtime cases for runtime packages, system applications, and built-in runtimes.
- Keep preflight read-only; do not invoke package locking or mounting.

## Capabilities

### New Capabilities
- `ralf-package-dependencies`: runtime availability validation for RALF packages during `LaunchApp` preflight.

## Impact

- `libpackage-sky/PackageImpl.cpp` runtime lookup.
- libpackage-sky README and this change's specification.
- Existing PackageManager wrapper and AppManager `LaunchApp` preflight; no interface changes are needed.

## Out of Scope

Transitive RALF manifest-layer discovery and constraint resolution during preflight, package installation, `PreloadApp` behavior, and changes to lock-time validation.
