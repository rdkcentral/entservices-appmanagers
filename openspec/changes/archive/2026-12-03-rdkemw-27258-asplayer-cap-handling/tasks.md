## 1. Runtime Capability Translation

- [x] 1.1 Map the exact `as-player` runtime token to `playercontrol` in `RuntimeManager/WindowManagerCapabilities.cpp`.
- [x] 1.2 Document the mapping in `RuntimeManager/WindowManagerCapabilities.h`, `RuntimeManager/RuntimeManager.md`, and `openspec/specs/RuntimeManager.spec.md`.

## 2. Regression Coverage

- [x] 2.1 Assert direct mapping, composition with existing capabilities, and rejection of lookalike tokens in `Tests/L0Tests/RuntimeManager/RuntimeManagerTest.cpp`.
- [x] 2.2 Compile and run a focused capability translation check; full L0 target execution remains outside this verification because `yaml-cpp` CMake package metadata is unavailable in this environment.
