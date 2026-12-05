## 1. Discovery

- [x] 1.1 Confirm how RALF metadata exposes runtime types and how `PackageDatabase` resolves installed runtimes.
- [x] 1.2 Route RALF app metadata through the existing runtime lookup and return the exact installed runtime ID/version; missing required runtime returns `FAILED`.
- [x] 1.3 Preserve existing no-runtime behavior for runtime packages, system apps, and built-in runtimes.

## 2. Integration

- [x] 2.1 Use the registered runtime metadata to resolve the required runtime independently of whether the app package is RALF or widget.
- [x] 2.2 Confirm the PackageManager wrapper checks the exact runtime state and `LaunchApp` rejects failures before queuing the launch.

## 3. Tests and docs

- [ ] 3.1 Add focused PackageManager L0 cases for a RALF runtime present and missing.
- [ ] 3.2 Add an AppManager L0 launch-rejection case for a missing RALF runtime. Depends on 2.2.
- [x] 3.3 Document runtime-only preflight and retain transitive RALF manifest dependency handling in the lock path.
- [ ] 3.4 Build and validate in a Linux/Thunder environment with `ENABLE_RALF_PACKAGE_SUPPORT` and `RALF_PACKAGE_SUPPORT` enabled; keep `USE_LIBPACKAGE_RALF` disabled for the PackageDatabase-backed implementation. Depends on 3.1, 3.2.
