## Context

AppManager LaunchApp selects an INSTALLED application/version from ListPackages before queuing asynchronous work. PackageManager owns installation states; libpackage-sky owns the widget database and runtime selection. Widget metadata declares a runtime type, not arbitrary dependency IDs or version constraints.

## Data flow

```text
LaunchApp -> IPackageInstaller::PackagesRequired
         -> PackageManagerImplementation -> IPackageImpl::PackagesRequired
         -> widget database metadata + findRuntime
         <- resolved runtime ID/version
         <- exact INSTALLED package records
         -> validate records -> enqueue launch
```

## Contracts

The public query takes the exact application ID/version and returns an IPackageIterator containing dependencies only. Success with no dependencies returns a valid empty iterator. Failure leaves the output null. Empty input or an unavailable application/version returns ERROR_INVALID_PARAMETER; an uninitialized cache returns ERROR_UNAVAILABLE; unresolved dependencies or unavailable dependency states return ERROR_GENERAL.

The backend query returns Result and NameValues (dependency ID/version pairs). It clears the output before lookup, validates the application's version, reads metadata without loadPackage/extraction, and resolves the runtime through the same findRuntime operation used by Lock. Runtime packages and application/system need no runtime companion. HTML falls back to the built-in runtime only when no installed package runtime is selected, preserving Lock's behavior.

The widget format has at most one runtime dependency; RALF transitive graphs and constraints are not implemented. The separate RALF provider returns SUCCESS with an empty list and a warning log until RALF discovery is implemented as follow-up work.

PackageManager checks the root and each exact dependency under mtxState and maps cached metadata to the existing public Package record. LaunchApp checks query status, a non-null iterator, nonempty dependency identity/version, and INSTALLED state before queuing. It releases returned iterators on both success and failure. Lock-time checks remain authoritative if installation changes after preflight.

JSON-RPC request:

```json
{"jsonrpc":"2.0","id":1,"method":"org.rdk.AppPackageManager.packagesRequired","params":{"packageId":"CobaltApp","version":"1.0"}}
```

The response uses the existing Package iterator result schema, rather than introducing a new constraint schema. No manual JSON-RPC registration is added: existing JPackageInstaller registration exposes the regenerated method.

## Compatibility and configuration

Interface additions change ABI; all providers and consumers require coordinated rebuilds. No CMake changes, flags, or new dependencies are planned. Preload and built-in runtime behavior remain unchanged. RALF queries are intentionally unsupported until their metadata and constraint APIs are available.

## Verification

Focused tests cover empty/no-dependency results, exact runtime version mapping, backend failure, missing/wrong-version/non-installed cached dependencies, malformed/null iterators, and rejecting launch before package locking. Existing successful launch tests receive explicit empty dependency iterators. The local Windows environment lacks OpenSpec, a Linux SDK, and C++ tools; report any unexecuted build/tests rather than claiming verification.
