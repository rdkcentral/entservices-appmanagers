## Why

`Install`, `Config`, `PackageState`, `Lock` and the other `IPackageInstaller`/`IPackageHandler` methods no longer take a `version`: AppPackageManager resolves the installed version itself. The new `PackagesRequired` API still asks callers for an exact version, which is inconsistent and forces AppManager to pass a value PackageManager already owns (RDKEMW-28528). Its name also does not follow the getter style of the other query methods (`GetConfigForPackage`, `GetLockedInfo`).

## What Changes

- Change `IPackageInstaller::PackagesRequired(packageId, version, packages)` to `GetPackagesRequired(packageId, packages)` in entservices-apis (JSON-RPC `packagesRequired` becomes `getPackagesRequired`), and declare it last in `IPackageInstaller` so existing COM-RPC method slots keep their positions.
- PackageManager resolves the installed version with `GetInstalledVersion(packageId)`, as `Config` and `PackageState` do, and still passes that exact version to the backend, whose method is renamed from `IPackageImpl::PackagesRequired` to `GetPackagesRequired` in eshelpers to follow its getter naming (`GetFileMetadata`, `GetInstalledPackageMetadata`).
- AppManager `LaunchApp` calls `GetPackagesRequired(appId, dependencies)`.
- Update L0/L1 mocks, tests, module docs and specs.
- **BREAKING** The public COM-RPC/JSON-RPC method is renamed and its `version` param removed. entservices-apis, generated stubs, and every `IPackageInstaller` implementation/consumer must be rebuilt together, and the pinned `INTERFACES_REF` updated.

## Capabilities

### Modified Capabilities
- PackageManager: `PackagesRequired` is renamed to `GetPackagesRequired` and no longer accepts a version.
- AppManager: launch preflight no longer passes a version.

## Impact

Repositories: entservices-apis (interface + generated docs), eshelpers (backend method name), entservices-appmanagers. Specs: `openspec/specs/PackageManager.spec.md`, `openspec/specs/AppManager.spec.md`. No new dependencies or CMake options. The backend `IPackageImpl::GetPackagesRequired` keeps its version argument, like backend `Install`/`Lock`. Every `IPackageImpl` implementation (e.g. the libpackage backend) must rename its override in the same release: eshelpers provides a default `return SUCCESS`, so an implementation left with the old name still compiles but is never called, and dependency checks would always pass.

## Non-goals

Changing dependency resolution, RALF behaviour, the backend `IPackageImpl` contract other than the method name (it keeps its version argument), or the returned `Package` record.
