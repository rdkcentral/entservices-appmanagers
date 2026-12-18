## 1. Interface (entservices-apis)

- [x] 1.1 `apis/AppPackageManager/IAppPackageManager.h`: remove `version` from `PackagesRequired`, update doc comments and `@retval` text.
- [x] 1.1a Rename to `GetPackagesRequired` (`@text getPackagesRequired`) and move it after `GetConfigForPackage`. Acceptance: signature is `GetPackagesRequired(const string& packageId, IPackageIterator*& requiredPackages)` and is the last method of `IPackageInstaller`. Patch prepared locally, not pushed.
- [x] 1.1b Return the dependencies as `std::vector<Package>& requiredPackages /* @out @restrict:32 @text packages */` instead of `IPackageIterator*&` (supported by Thunder R4.4 COM-RPC and JSON-RPC generators). Patch prepared locally, not pushed.
- [ ] 1.2 Merge the apis change, regenerate API docs, then update `INTERFACES_REF` in `.github/workflows/L0-tests.yml`, `L1-tests.yml`, `L2-tests.yml` and `native_full_build.yml` of this repo. Depends on 1.1. (Owner: developer; needs the merged apis commit hash.)

## 1b. Backend interface (eshelpers)

- [x] 1b.1 `packager/IPackageImpl.h`: rename `PackagesRequired` to `GetPackagesRequired`, keeping `version`. Patch prepared locally, not pushed.
- [ ] 1b.2 Rename the override in every `IPackageImpl` implementation (libpackage backend and any vendor backends) in the same release. Add `override` there so a name mismatch fails to compile. (Out of this repo.)

## 2. Implementation (entservices-appmanagers)

- [x] 2.1 `PackageManager/PackageManagerImplementation.h/.cpp`: new signature; resolve version with `GetInstalledVersion`; known-but-not-installed → `ERROR_GENERAL`, unknown → `ERROR_INVALID_PARAMETER`. Backend call still passes the resolved version. Depends on 1.1.
- [x] 2.2 `AppManager/AppManagerImplementation.cpp` `LaunchApp`: call `GetPackagesRequired(appId, dependencies)`. Depends on 1.1.

## 3. Tests and mocks

- [x] 3.1 `Tests/mocks/PackageManagerMock.h`, `Tests/L0Tests/common/AppManagerL0Mock.hpp` (incl. `DependenciesHandler`), `Tests/L0Tests/PreinstallManager/ServiceMock.h`: new signature.
- [x] 3.2 `Tests/L1Tests/tests/test_AppManager.cpp`: two-argument `ON_CALL`.
- [x] 3.3 `Tests/L0Tests/PackageManager/PackageManager_ImplementationTests.cpp`: drop version arguments; replace empty-version / wrong-version cases with unknown-package and known-but-uninstalled cases.
- [x] 3.4 `Tests/L0Tests/AppManager/AppManager_ImplementationTests.cpp`: handler takes only the app ID.
- [x] 3.6 Rename public-API test cases and counters to `GetPackagesRequired`; rename the backend test dummy method `IPackageImplDummy::GetPackagesRequired` and the PackageManager backend call to match eshelpers.
- [ ] 3.5 Shared mock in entservices-testframework (if it implements `IPackageInstaller`): same signature change. (Out of this repo.)

## 4. Docs and specs

- [x] 4.1 `PackageManager/PackageManager.md`, `AppManager/AppManager.md`, `openspec/specs/PackageManager.spec.md`, `openspec/specs/AppManager.spec.md`.

## 5. Verification

- [ ] 5.1 Build and run L0/L1 in CI with the updated `INTERFACES_REF`. Local environment has no Thunder SDK; only static checks (`grep` for stale call sites, `git diff --check`) were run.
