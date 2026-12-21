# Grinch on Fabric 1.21.11

The startup mod is built as **grinch-fabric-1.21.11.jar**. It targets Minecraft
1.21.11, Fabric Loader 0.19.2 or newer, and 64-bit Java 21 on Windows x64.
Fabric Loader supplies the client entry point and Mixin runtime.

1. Place the JAR in the Minecraft instance's mods folder.
2. Start that instance with its Fabric 1.21.11 profile.
3. Press **Right Shift** to open Grinch, or use the menu key from your saved
   profile. **Prime Chunk Finder** is under **Utility**. **Player Bypass** is
   under **Visual**.

Grinch is intended for local worlds. Saved profiles and HUD positions use
`%LOCALAPPDATA%\Grinch`.

Fabric invokes the [client entry point](https://wiki.fabricmc.net/documentation:entrypoint)
during startup. It loads the bundled native library from the instance's
config/grinch/native directory. The library cache is keyed by the DLL's SHA-256,
so replacing the mod JAR selects the matching DLL on the next launch. During
rendering, a Mixin calls the native presenter before the game swaps its
OpenGL buffers. Normal client shutdown stops the activity observer and saves
client settings.

The Minecraft console reports when Grinch has loaded and rendered its first
frame. Set `GRINCH_DEBUG=1` before launching for additional detail in
`%LOCALAPPDATA%\Grinch\debug.log`.

## Build from source

Use an x64 MSVC developer shell with CMake, Ninja, and Java 21. The build uses
the Fabric Loader and Sponge Mixin JARs from the installed Minecraft profile.
CMake defaults to the Minecraft Launcher library directory. For another
launcher, pass GRINCH_FABRIC_LOADER_JAR and GRINCH_FABRIC_MIXIN_JAR as CMake file path
options. Point JAVA_HOME at your JDK.

    cmake -S . -B build-fabric -G Ninja -DCMAKE_BUILD_TYPE=Release -DGRINCH_BUILD_FABRIC=ON
    cmake --build build-fabric --target grinch_fabric grinch_activity_tests
    ctest --test-dir build-fabric --output-on-failure

The mod JAR is written to build-fabric/grinch-fabric-1.21.11.jar. CTest covers
the activity analysis, registered modules and settings, and the Java observer
with JNI checking enabled.
