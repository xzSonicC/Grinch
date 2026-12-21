# Grinch

Grinch is a Windows x64 utility client for **Minecraft Java Edition 1.21.11** on Fabric. It includes a ClickGUI, configurable HUD, and gameplay, visual, and utility modules.

**Supported Minecraft version: 1.21.11.**

## Getting started

1. Launch Minecraft Java Edition **1.21.11** with its Fabric profile and enter a world.
2. Open `Grinch.exe` and select **Internal** for the in-game menu or **External** for the standalone window.
3. Press **Right Shift** to toggle the menu; choose modules and adjust their settings there.

The launcher bundles the components needed by its two modes. If you do not have a launcher executable, build it from source using the instructions below. A separate startup mod is also available; see [Fabric startup](docs/fabric-startup.md) and [README-FABRIC.md](README-FABRIC.md).

## Requirements

- Windows x64 and Minecraft Java Edition **1.21.11**.
- A Fabric 1.21.11 profile and 64-bit Java 21. The optional startup mod requires Fabric Loader 0.19.2 or newer.
- A built `Grinch.exe` for launcher mode, or the separately built Fabric JAR for startup mode.

## Features

- **ClickGUI and HUD:** configure modules, keybinds, HUD elements, profiles, and friends.
- **Combat, movement, visual, and utility modules:** browse their categories in the menu to configure individual features.
- **Player Bypass:** under **Visual**, estimates possible areas of player activity from observations such as entity IDs, sounds, and interactions. It can display candidate chunks, tracers, a mini-map, and waypoints. Results are estimates; Auto TP is off by default. It requires internal world observations.
- **Prime Chunk Finder:** under **Utility**, highlights possible activity based on block-light and redstone changes in loaded chunks.

Grinch is intended for local worlds; use multiplayer features only where the server permits them.

## Build from source

Open a Visual Studio x64 developer shell with MSVC, the Windows SDK, CMake 3.24 or newer, and Ninja. Set `JAVA_HOME` to a 64-bit Java 21 JDK, or put its `bin` directory on `PATH`.

```powershell
.\build.ps1
ctest --test-dir build-release --output-on-failure
```

The launcher is written to `build-release\Grinch.exe`. The build compiles and bundles the native client and Java agent from the included sources.

To build the optional Fabric startup JAR, first install the matching Fabric profile and its libraries:

```powershell
.\build.ps1 -Fabric
ctest --test-dir build-fabric-release --output-on-failure
```

The output is `build-fabric-release\grinch-fabric-1.21.11.jar`. Place it in the selected instance's `mods` folder and launch the Fabric profile. See the [Fabric build guide](docs/fabric-startup.md) for custom library paths.

## Settings and troubleshooting

Settings, profiles, friends, and HUD positions are stored in `%LOCALAPPDATA%\Grinch`. On first run, existing data may be copied from the previous data directory.

- If the launcher cannot find the game, confirm Minecraft 1.21.11 is running before opening Grinch and that the correct Fabric profile is active.
- If the menu does not open, try Right Shift or the menu key saved in your profile.
- For the startup mod, confirm the JAR is in the active instance's `mods` folder and the profile uses the required Fabric and Java versions. Set `GRINCH_DEBUG=1` before starting the game to record additional detail in `%LOCALAPPDATA%\Grinch\debug.log`.
- To remove the startup mod, close Minecraft and remove the JAR from the `mods` folder. Saved profiles remain in `%LOCALAPPDATA%\Grinch`.

## Project layout

- `loader/`, `internal/`, `desktop/`, and `agent/`: launcher, native clients, and Java agent.
- `core/` and `modules/`: shared client logic, integration, and modules.
- `fabric/`: optional startup mod and native integration.
- `tests/`, `docs/`, and `tools/`: tests, documentation, and development tools.
- `vendor/`: bundled third-party source and notices.

See [Activity modules](docs/activity-modules.md) for behavior, tests, and source provenance. Third-party notices are included under `vendor/`.
