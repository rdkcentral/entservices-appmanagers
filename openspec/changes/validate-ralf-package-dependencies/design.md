## Context

The widget change added `PackagesRequired(packageId, version, IPackageIterator*&)`. The widget backend returns at most one exact runtime dependency. The RALF backend is a temporary no-op returning `SUCCESS` with an empty list, so RALF launches are not blocked but also not validated.

## Goals / Non-Goals

**Goals**
- Return the full transitive dependency set for a RALF package.
- Respect declared version constraints.
- Keep `LaunchApp` failing synchronously when any dependency is missing or not `INSTALLED`.

**Non-Goals**
- Installing missing dependencies.
- Changing `PreloadApp`.
- Replacing lock-time validation.

## Decisions

1. **Discovery source.** Read dependency declarations from the installed RALF archive at `<packageDir>/<id>/package.wgt`. This is the active package slot used by the RALF provider's `Initialize` and `Lock`; the provider does not have a `PackageDatabase` dependency.
2. **Traversal.** Depth-first walk with a visited set keyed by package ID; a cycle or unresolved dependency returns `FAILED`. The root package is excluded from the output.
3. **Constraints.** The current RALF provider stores one active archive per package ID. Match each constraint against that archive's numeric `version()` and return its public `versionName()` as the concrete `{id, version}`. This keeps the public interface unchanged and the wrapper's exact `INSTALLED` check valid.
4. **Failure policy.** Once discovery exists, any unresolved dependency or constraint failure returns `FAILED`; no partial results are returned.
5. **Mixed backends.** Open question: which backend answers for a package registered by both. Proposal: use the format recorded in `PackageDatabase` for the exact `{id, version}`.
6. **RALF metadata shape.** `Metadata::dependencies()` exposes each declaration as a dependency ID and a `VersionConstraint`; constraints are evaluated against `VersionNumber` values with `isSatisfiedBy()`, not by exact string comparison. Current RALF lock code resolves every declared entry and fails if any entry cannot be resolved, with no optionality branch, so discovery should treat every declaration as required.
7. **RALF package roles.** `Metadata::type()` exposes `PackageType` values including `Base`, `Runtime`, and `Application` (the provider's existing diagnostic labels other values as `Other`). The RALF handler treats `Base` as a base layer; runtime role is also signalled by a `runtime/` MIME type, and service role by `serviceInfo()`. Discovery should rely on dependency declarations rather than inferring dependencies from package role.

## Risks / Trade-offs

- The resolved version at preflight may differ from the one resolved at lock time if installs change in between. Lock-time validation remains authoritative.
- Moving from the temporary no-op to real validation can newly block RALF launches; roll out with L0 coverage first.

## Open Questions

- Which backend answers when widget and RALF implementations both have a package registered? This remains for integration task 2.1.
