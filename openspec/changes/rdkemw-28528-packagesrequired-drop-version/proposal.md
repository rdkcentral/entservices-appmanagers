## Why

`Install`, `Config`, `PackageState`, `Lock` and the other `IPackageInstaller`/`IPackageHandler` methods no longer take a `version`: AppPackageManager resolves the installed version itself. The new `PackagesRequired` API still asks callers for an exact version, which is inconsistent and forces AppManager to pass a value PackageManager already owns (RDKEMW-28528).

## What Changes

- Change `IPackageInstaller::PackagesRequired(packageId, version, packages)` to `PackagesRequired(packageId, packages)` in entservices-apis.
- PackageManager resolves the installed version with `GetInstalledVersion(packageId)`, as `Config` and `PackageState` do, and still passes that exact version to the backend `IPackageImpl::PackagesRequired`.
- AppManager `LaunchApp` calls `PackagesRequired(appId, dependencies)`.
- Update L0/L1 mocks, tests, module docs and specs.
- **BREAKING** The public COM-RPC/JSON-RPC signature changes (`version` param removed). entservices-apis, generated stubs, and every `IPackageInstaller` implementation/consumer must be rebuilt together, and the pinned `INTERFACES_REF` updated.

## Capabilities

### Modified Capabilities
- PackageManager: `PackagesRequired` no longer accepts a version.
- AppManager: launch preflight no longer passes a version.

## Impact

Repositories: entservices-apis (interface + generated docs), entservices-appmanagers. Specs: `openspec/specs/PackageManager.spec.md`, `openspec/specs/AppManager.spec.md`. No new dependencies or CMake options. The eshelpers/libpackage-sky backend `IPackageImpl::PackagesRequired` keeps its version argument (unchanged, like backend `Install`/`Lock`).

## Non-goals

Changing dependency resolution, RALF behaviour, the backend `IPackageImpl` contract, or the returned `Package` record.
