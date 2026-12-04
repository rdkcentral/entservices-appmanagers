## 1. Backend contract and widget discovery

- [x] 1.1 Update eshelpers/packager/IPackageImpl.h and libpackage-sky/PackageImpl.h to use Result and NameValues; acceptance: no Thunder types cross the backend boundary.
- [x] 1.2 Implement libpackage-sky/PackageImpl.cpp discovery using database metadata and findRuntime; acceptance: exact runtime version, built-in exceptions, and missing requirements are handled without locking/extraction. Depends on 1.1.
- [x] 1.3 Update the separate RALF provider to implement the new pure virtual method as a warned no-op returning success with no dependencies; acceptance: RALF launches are not blocked pending follow-up work. Depends on 1.1.

## 2. Public API and launch integration

- [x] 2.1 Complete entservices-apis/apis/AppPackageManager/IAppPackageManager.h documentation and affected mocks in appmanagers and testframework; acceptance: all IPackageInstaller implementations declare the method. Depends on 1.1.
- [x] 2.2 Complete PackageManager/PackageManagerImplementation.cpp wrapper; acceptance: null-on-error, exact INSTALLED root/dependencies, complete iterator mapping, and logged failures. Depends on 1.2 and 2.1.
- [x] 2.3 Integrate AppManager/AppManagerImplementation.cpp LaunchApp preflight; acceptance: failure/null/invalid dependency results never enqueue and every returned iterator is released. Depends on 2.2.

## 3. Verification and documentation

- [x] 3.1 Add focused PackageManager and AppManager tests and update successful launch mock setup; acceptance: dependency errors reject launches and valid dependency-free launches retain behavior. Depends on 2.3.
- [x] 3.2 Document widget-only scope, deferred RALF behavior, and coordinated ABI rebuild in module/API docs; acceptance: no claim of full dependency-graph support. Depends on 2.3.
- [ ] 3.3 Run focused builds/tests and API generation where available, plus git diff --check in all changed repositories; acceptance: report exact results and any environment blockers. Depends on 3.1 and 3.2.

### Validation status

- Passed the existing entservices-apis incremental header validator for IAppPackageManager.h.
- Regenerated AppPackageManager API documentation with the existing header generator; preserved valid GitHub URL separators on Windows.
- Passed git diff HEAD --check in all five repositories (CRLF-aware checking for the shared testframework mock).
- VS Code reported no diagnostics for the changed production implementation/interface files.
- C++ compilation, generated COM-RPC/JSON-RPC stub builds, and L0/L1 execution remain unverified: CMake, a C++ compiler, and a Linux SDK are unavailable on this machine. Task 3.3 remains open pending a configured build environment.
