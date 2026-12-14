## Why

Applications that declare the `as-player` runtime capability need the corresponding RDKWindowManager client capability when RuntimeManager creates their display. Without translation, the window manager cannot apply its player-control access policy from the app's package capability.

## What Changes

- Map the exact `as-player` runtime token to the RDKWindowManager capability `playercontrol`.
- Preserve composition with other mapped capabilities and ignore lookalike tokens.
- Add regression assertions for the mapping and its negative cases.

## Capabilities

### New Capabilities

None.

### Modified Capabilities

- `RuntimeManager`: Translate the app's `as-player` capability during window display creation.

## Impact

Changes are limited to RuntimeManager capability translation, its L0 regression coverage, and documentation. No public API, package metadata, dependency, or CMake changes are required.

## Non-goals

- Changing player ownership lifecycle, playback behavior, or surface configuration.
- Changing extension loading configuration or the SkyPlayer deployment manifest.
- Granting the capability based on app ID; this change translates an already-present runtime token.
