## MODIFIED Requirements

### Requirement: Launch dependency preflight
`LaunchApp` SHALL call `GetPackagesRequired(appId, packages)` without a version after confirming the app is installed, and SHALL reject the launch synchronously on failure, a null iterator, or any dependency that is not `INSTALLED`.

#### Scenario: Preflight call
- **WHEN** `LaunchApp("app")` runs for an installed app
- **THEN** AppManager calls `GetPackagesRequired` once with `packageId == "app"` and no version argument
