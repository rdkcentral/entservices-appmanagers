## Context

RuntimeManager already derives RDKWindowManager capabilities from the comma-separated runtime capability string when `WindowManagerConnector::createDisplay` is called. The `as-player` token was not included in that translation, so the app's player requirement did not reach the display's client capability list.

## Decision

Add an exact-token mapping in `buildWindowManagerCapabilities`:

```text
as-player -> playercontrol
```

The existing parser removes any `=value` suffix before matching. The new mapping follows that behavior and composes with the existing comma-separated permissions. It does not alter application metadata or runtime payload production.

## Data Flow

```text
Package/runtime capabilities
  -> WindowManagerConnector::createDisplay
  -> buildWindowManagerCapabilities
  -> RDKWindowManager::CreateDisplay(client capabilities)
```

## Compatibility and Scope

The change is additive: apps without `as-player` retain their existing capability list, and unrelated capabilities are unchanged. This token translation only controls the capability passed at display creation; it does not transfer player ownership, select an owner, or launch playback. No API or build configuration changes are required.

## Verification

The L0 test checks the exact mapping, composition with `suspend-mode`, and rejection of lookalike tokens. A focused C++ executable using `WindowManagerCapabilities.cpp` passed these assertions. The full RuntimeManager L0 target was not run because its build configuration in this environment requires unavailable `yaml-cpp` package metadata.
