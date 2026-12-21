# Grinch for Minecraft 1.21.11

Grinch is a Windows x64 Fabric client for **Minecraft Java Edition 1.21.11**. It includes an in-game ClickGUI, a configurable HUD, a wide selection of PvP modules, and activity overlays such as **Player Bypass** and **Prime Chunk Finder**.

> **Use at your own risk.** Grinch is intended for local worlds. Use it in multiplayer only where the server explicitly permits these features. Servers may restrict gameplay automation, combat assistance, and overlays.

## Requirements

| Component | Required version |
| --- | --- |
| Minecraft Java Edition | **1.21.11** |
| Fabric Loader | 0.19.2 or newer in the 1.21.11 profile |
| Java | 64-bit Java 21 |
| Operating system | Windows x64 |

## Install and start

1. Install and start a Fabric profile for **Minecraft 1.21.11** once, then close the game.
2. Place `grinch-fabric-1.21.11.jar` in that instance’s `mods` folder. The default Minecraft Launcher location is `%APPDATA%\.minecraft\mods`. Other launchers may use a separate folder for each instance.
3. Start the Fabric profile. Grinch loads when Minecraft starts.
4. Press **Right Shift** to open the ClickGUI. If your saved profile uses another key, use that key.

## Features

- **PvP modules.** Browse **Combat** for Aim Assist, Auto Clicker, Triggerbot, Hit Select, Sprint Reset, Shield Breaker, Auto Crystal, and additional combat modules. Each module has its own controls in the ClickGUI.
- **Player Bypass.** Open **Visual → Player Bypass** to see possible areas of player activity inferred from game observations such as entity IDs, sounds, and block interactions. The overlay can show candidate chunks, tracers, a mini-map, and waypoints for the current world session. These are estimates. **Auto TP** is off by default.
- **Prime Chunk Finder.** Open **Utility → Prime Chunk Finder** for an overlay that highlights possible activity based on block-light and redstone changes in loaded chunks.
- **Visuals and utilities.** Configure Block ESP, Freelook, the inventory HUD, module indicators, and notifications. Grinch also supports keybinds, saved profiles, and a friends list.

## Build the Fabric JAR

Use a Visual Studio x64 developer shell with MSVC, the Windows SDK, CMake 3.24 or newer, Ninja, and a 64-bit Java 21 JDK. Set `JAVA_HOME` to that JDK. Install the matching Fabric profile first so the build can find Fabric Loader and Sponge Mixin in the Minecraft libraries directory.

```powershell
.\build.ps1 -Fabric
ctest --test-dir build-fabric-release --output-on-failure
```

The build writes `build-fabric-release\grinch-fabric-1.21.11.jar`. Copy that JAR to the target instance’s `mods` folder. For custom launcher library paths, see the [Fabric build guide](docs/fabric-startup.md).

## Settings and troubleshooting

- Profiles, HUD positions, and the friends list are stored under `%LOCALAPPDATA%\Grinch`.
- If the game opens without Grinch, confirm the active profile uses Minecraft **1.21.11** and Fabric, the JAR is in that profile’s `mods` folder, and the profile uses 64-bit Java 21.
- If the menu stays closed, check the saved menu key and look for Grinch’s startup messages in the instance log. Set `GRINCH_DEBUG=1` before starting the game for additional detail in `%LOCALAPPDATA%\Grinch\debug.log`.
- To remove the mod, close Minecraft and remove the JAR from the instance’s `mods` folder. Profiles remain under `%LOCALAPPDATA%\Grinch`.

## Further reading

- [Fabric startup and build configuration](docs/fabric-startup.md)
- [Player Bypass and Prime Chunk Finder behavior](docs/activity-modules.md)
- Third-party source and notices are in `vendor/`.

