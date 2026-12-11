## Context

Related specs: `openspec/specs/PackageManager.spec.md`, `openspec/specs/AppManager.spec.md`, and the in-flight change `validate-widget-package-dependencies`, which introduced `GetPackagesRequired(packageId, version, packages)`.

Other public PackageManager methods (`Config`, `PackageState`, `Lock`, `Unlock`, `GetLockedInfo`) take only `packageId` and look up the version with `GetInstalledVersion(packageId)`. `GetPackagesRequired` is aligned with them.

## Data flow

```text
LaunchApp(appId)
  -> ListPackages -> checkInstallDetails (installed? version for logs/telemetry)
  -> IPackageInstaller::GetPackagesRequired(appId)
       -> PackageManagerImplementation
            version = GetInstalledVersion(appId)        (under mtxState)
            root must be INSTALLED
            -> IPackageImpl::GetPackagesRequired(appId, version, NameValues)   (backend renamed, keeps version)
            <- exact dependency ID/version pairs, each checked INSTALLED
  <- IPackageIterator (may be empty)
  -> validate entries -> enqueue launch
```

## API change

Before:

```json
{"jsonrpc":"2.0","id":1,"method":"org.rdk.AppPackageManager.packagesRequired","params":{"packageId":"CobaltApp","version":"1.0"}}
```

After:

```json
{"jsonrpc":"2.0","id":1,"method":"org.rdk.AppPackageManager.getPackagesRequired","params":{"packageId":"CobaltApp"}}
```

Response is unchanged (existing `Package` iterator schema):

```json
{"jsonrpc":"2.0","id":1,"result":[{"packageId":"CobaltRuntime","version":"2.0","state":"INSTALLED","digest":"","sizeKb":0,"packageType":"runtime"}]}
```

COM-RPC: `Core::hresult GetPackagesRequired(const string& packageId, IPackageIterator*& requiredPackages /* @out @text packages */)`, declared after `GetConfigForPackage` so the existing `IPackageInstaller` method order (and COM-RPC method indices) is unchanged.

## Error contract

| Condition | Result | `packages` |
|---|---|---|
| Empty `packageId` | `ERROR_INVALID_PARAMETER` | null |
| Cache not initialised | `ERROR_UNAVAILABLE` | null |
| Package ID never seen by PackageManager | `ERROR_INVALID_PARAMETER` | null |
| Package known but no installed version (e.g. uninstalled, install failed) | `ERROR_GENERAL` | null |
| Installed version is `UNINSTALL_BLOCKED`, not `INSTALLED` | `ERROR_GENERAL` | null |
| Backend failure / bad or not-installed dependency | `ERROR_GENERAL` | null |
| Success | `ERROR_NONE` | valid, possibly empty |

"Known but not installed" mirrors `Config`: an ID that appears in `mState` or `mLastInstallState` is not an invalid parameter.

## Compatibility and configuration

Breaking public interface change; entservices-apis must merge first and the `INTERFACES_REF` pins in `.github/workflows/L0-tests.yml` and `L1-tests.yml` updated to that commit. No CMake changes. Behaviour for launches is unchanged: AppManager already used the version PackageManager reports as installed.
