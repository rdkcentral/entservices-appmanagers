## ADDED Requirements

### Requirement: Forward AS-player capability to the window manager
When RuntimeManager creates a display for an application whose runtime capabilities include the exact token `as-player`, it SHALL include the RDKWindowManager client capability `playercontrol` in the display creation request.

#### Scenario: AS-player application creates a display
- **WHEN** RuntimeManager creates an application display with runtime capability `as-player`
- **THEN** the RDKWindowManager client capability list contains `playercontrol`

#### Scenario: AS-player combines with other display capabilities
- **WHEN** the runtime capabilities contain `as-player` and other mapped capabilities
- **THEN** RuntimeManager SHALL include `playercontrol` alongside those mapped capabilities

#### Scenario: Similar token does not grant player control
- **WHEN** runtime capabilities contain `not-as-player` or `as-player-extra` without the exact `as-player` token
- **THEN** RuntimeManager SHALL NOT include `playercontrol`
