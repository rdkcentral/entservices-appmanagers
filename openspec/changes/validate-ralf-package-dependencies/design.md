## Context

The widget change added `PackagesRequired(packageId, version, IPackageIterator*&)` (now `GetPackagesRequired(packageId, std::vector<Package>&)`) to check a package's required runtime before `PackageLock`. RALF metadata is registered in `PackageDatabase` with its MIME type in `PackageMetadata.runtime`; the existing `findRuntime` mapping can therefore resolve a RALF app's `application/<type>` runtime to an installed `runtime/<type>` package.

## Goals / Non-Goals

**Goals**
- Check that a RALF app's required runtime package is installed before launch.
- Reuse the current runtime lookup and exact `{id, version}` validation path.
- Keep `LaunchApp` failing synchronously when the runtime is missing or not `INSTALLED`.

**Non-Goals**
- Installing missing dependencies.
- Changing `PreloadApp`.
- Calling `PackageLock` or mounting packages during preflight.
- Traversing RALF manifest-layer dependencies or resolving their version constraints during preflight.
- Replacing lock-time validation.

## Decisions

1. **Runtime lookup.** Do not special-case RALF package format in `GetPackagesRequired`; use the registered `PackageMetadata.runtime` value with `PackageDatabase::findRuntime`, as for widget packages.
2. **No-runtime cases.** Runtime packages, `application/system`, and built-in runtimes need no package dependency and retain the existing success behavior.
3. **Result shape.** Return the exact installed runtime `{id, version}`. The existing PackageManager wrapper verifies that exact state is `INSTALLED`.
4. **Failure policy.** Missing runtime metadata, an unresolved required runtime, or a runtime without a concrete installed version returns `FAILED`; the output remains empty.
5. **No side effects.** Preflight does not call `RalfPackageHandler::lockRuntime`, `Lock`, or any mount operation. The existing lock path remains authoritative for actual mounting and RALF manifest-layer validation.
6. **Scope.** The PackageDatabase-backed provider handles RALF app runtime availability. The standalone `RALF/PackageImpl.cpp` provider and transitive RALF manifest dependency discovery are not changed by this runtime-only behavior.

## Risks / Trade-offs

- The runtime could be removed or replaced after preflight. Lock-time validation remains authoritative.
- RALF apps without an installed required runtime will now fail before launch instead of reaching a black screen.

## Open Questions

- None for runtime availability. Transitive RALF manifest dependency preflight is deferred.
