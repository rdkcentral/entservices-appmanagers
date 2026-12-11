## MODIFIED Requirements

### Requirement: Query required packages for an installed package
`IPackageInstaller::GetPackagesRequired` SHALL take only a package ID and an output iterator. PackageManager SHALL resolve the installed version itself, the same way `Config` and `PackageState` do, and query the backend for that exact version. It SHALL return only exact `INSTALLED` dependencies, excluding the requested package, and a valid empty iterator when none are needed.

#### Scenario: Query without a version
- **WHEN** a client calls `GetPackagesRequired("DependencyApp", packages)` and version `1.0` of `DependencyApp` is installed
- **THEN** PackageManager queries dependencies for `DependencyApp:1.0` and returns them with `ERROR_NONE`

#### Scenario: No package dependencies
- **WHEN** the installed package needs no package dependencies
- **THEN** the query returns `ERROR_NONE` with a valid empty iterator

#### Scenario: Unknown package
- **WHEN** the package ID is empty or has never been known to PackageManager
- **THEN** the query returns `ERROR_INVALID_PARAMETER` and a null iterator

#### Scenario: Known package that is not installed
- **WHEN** the package ID is known but has no `INSTALLED` version
- **THEN** the query returns `ERROR_GENERAL` and a null iterator

#### Scenario: Missing dependency
- **WHEN** a dependency returned by the backend is not installed at its exact version
- **THEN** the query returns `ERROR_GENERAL` and a null iterator
