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

1. **Discovery source.** Read dependency declarations from RALF package metadata already registered in `PackageDatabase`, matching how RALF `Lock` resolves dependency IDs.
2. **Traversal.** Depth-first walk with a visited set keyed by package ID; a cycle or unresolved dependency returns `FAILED`. The root package is excluded from the output.
3. **Constraints.** Resolve each constraint against installed versions using the same rules as RALF `Lock`, and return the concrete resolved `{id, version}`. This keeps the public interface unchanged and the wrapper's exact `INSTALLED` check valid.
4. **Failure policy.** Once discovery exists, any unresolved dependency or constraint failure returns `FAILED`; no partial results are returned.
5. **Mixed backends.** Open question: which backend answers for a package registered by both. Proposal: use the format recorded in `PackageDatabase` for the exact `{id, version}`.

## Risks / Trade-offs

- The resolved version at preflight may differ from the one resolved at lock time if installs change in between. Lock-time validation remains authoritative.
- Moving from the temporary no-op to real validation can newly block RALF launches; roll out with L0 coverage first.

## Open Questions

- How are RALF layer vs runtime package types exposed in metadata?
- Should resolved dependencies include optional ones?
