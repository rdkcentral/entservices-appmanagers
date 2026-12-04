## 1. Discovery

- [ ] 1.1 Confirm how RALF metadata exposes dependencies, constraints and package types; resolve design open questions.
- [ ] 1.2 Implement transitive, deduplicated discovery with cycle detection in `libpackage-sky/RALF/PackageImpl.cpp`; acceptance: root excluded, no partial results on failure. Depends on 1.1.
- [ ] 1.3 Resolve version constraints to concrete installed versions using RALF lock rules. Depends on 1.2.

## 2. Integration

- [ ] 2.1 Decide and implement backend selection when widget and RALF are both present. Depends on 1.1.
- [ ] 2.2 Verify the PackageManager wrapper and `LaunchApp` loop handle multiple dependencies and RALF package types. Depends on 1.3.

## 3. Tests and docs

- [ ] 3.1 Add RALF cases to `IPackageImplDummy` and PackageManager L0 tests: transitive, constraint hit/miss, cycle, missing dependency. Depends on 1.3.
- [ ] 3.2 Add AppManager L0 launch-rejection cases for RALF dependencies. Depends on 2.2.
- [ ] 3.3 Replace the "RALF returns empty list" notes in module docs, specs and libpackage-sky README. Depends on 1.3.
- [ ] 3.4 Build and run L0/L1 in a Linux/Thunder environment with `RALF_PACKAGE_SUPPORT` and `USE_LIBPACKAGE_RALF` enabled. Depends on 3.1, 3.2.
