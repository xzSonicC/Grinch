# Activity module ports

The internal client now registers **Prime Chunk Finder** under Utility and
**Player Bypass** under Visual. Both use Grinch's existing settings, profiles,
notifications, GUI hue, DrawList, and draggable HUD editor. Each module also
appears in the HUD section of Quality of Life. Color overrides are optional.

## Prime Chunk Finder

- Compares received block-light sections and redstone state changes below Y 0 in
  the Overworld and throughout the build height in the End.
- Establishes a baseline for newly received chunks and ignores activity in the
  current chunk. The Overworld also ignores chunks visited below Y 0.
- Filters light changes near amethyst and redstone ore.
- Draws filled chunk tiles and optional tracers using the current Grinch accent.
- Provides local chat, popup, and sound alerts with a cooldown. Coordinates are
  never sent through server chat.
- Limits cached chunks, visited chunks, displayed markers, pending events, and
  per-tick snapshot work. A dropped-event backlog forces a fresh baseline.

The read-only inbound observer preserves updates that could occur between
snapshots. When that observer is unavailable, the status card says **Snapshot
scan**; short on/off transitions can be missed in that fallback. Neither path
requests or force-loads additional chunks.

## Player Bypass

- Ports the entity-ID gap age estimate, initial-load baseline, outlier filtering,
  adaptive ID-rate calibration, spatial clustering, and weighted chunk grid.
- Enabling the module mid-session excludes the starting area. A fresh join or
  teleport collects a baseline for three seconds from the first eligible
  entity. Brief unloads preserve the existing baseline.
- The HUD counts preliminary clues separately. A visible area needs **Min
  Signs** clues (two by default) or one estimated age of at least 120 seconds.
  Findings settle for 500 ms. Clues that arrive after the initial load can
  take up to 20 seconds to qualify.
- If every candidate has the same score, the overlay and mini-map show the
  search boundary and center. The entire region remains in the survey.
  A strong age ranking replaces the grid with a 3 by 3 region. A sample
  reduced to the 1,024-observation limit cannot trigger that result.
- Collects received sound, workstation/storage, projectile, player-effect, and
  stable player-position clues. Unknown actors remain explicitly unconfirmed.
- Runs age ranking on a single worker using a copy of the area's clues and
  observations within 26 chunks and fewer than 5,000 IDs of an original clue.
- Guides a manual leave/wait/return mob survey using stable entity UUIDs.
  Supported survey cells are highlighted separately from the age estimate.
- Renders candidate tiles or boxes, beams, tracers, labels, guide arrows, a
  mini-map, and an activity/refinement card in Grinch's theme.
- Keeps find markers for the current world session. Profile settings persist
  through Grinch's existing configuration system; observations and waypoints do
  not cross world sessions.

Entity IDs provide a statistical age estimate, not a server creation timestamp.
The refinement percentage represents heuristic progress, not a probability.
Mob movement across an observation gap does not identify its cause, an exact
player position, or Y. The HUD labels this information as unconfirmed.

**Auto TP defaults off.** If explicitly enabled, it accepts one slash command,
has a minimum 10-second command interval, observes the configured command
limit, and can stop on a find. The optional menu item selector applies only
while awaiting that command's container. Closing or disabling the module stops
this workflow. Survey movement is always manual. The next-area and repeat-survey
keys can be assigned in the normal settings panel.

## Runtime integration

The production target is Windows x64, C++17, Minecraft/Fabric 1.21.11, Java 21.
The optional data interfaces on `Game` report their capabilities explicitly.
The JNI adapter reads already-loaded chunks, packed block palettes, block-light
data, and entity identities. Other adapters report unsupported internal data
rather than returning invented observations.

The small Java observer is built from `internal/observe/ActivityObserver.java`
with Java 21 and embedded in the internal DLL. It installs one inbound observer
on the connection's own event executor. It forwards every packet and inbound
lifecycle callback unchanged. Observation failures leave forwarding intact.
Copied events cross a bounded native queue; network callbacks use their own
JNIEnv. When neither activity module is enabled, the owned handler is removed.

For installation as a startup mod in a Fabric 1.21.11 profile, see
[Grinch on Fabric 1.21.11](fabric-startup.md).

## Build and checks

Configure under an x64 MSVC developer environment with CMake and Ninja. Supply a
Java 21 `JAVA_HOME`, or set `GRINCH_ACTIVITY_JAVAC` to its `javac.exe`. The existing
project JNI include configuration must point to that JDK's headers.

```powershell
cmake -S . -B build-modules -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-modules --target grinch_internal grinch_external grinch_activity_tests
ctest --test-dir build-modules --output-on-failure
```

The relevant output is `build-modules/grinch-internal.dll`. No loader or game is
launched by these checks. Use a fresh Minecraft process when replacing an
already-loaded native DLL. Tests cover negative coordinates, padded/global
palettes, light/redstone baselines, natural-source and own-chunk filtering,
ID outliers, delayed entity arrivals, area reporting, grid rendering,
refinement, cancellation, world changes, survey phases, registered
settings, theme colors, HUD bounds, JNI copying, and unchanged packet forwarding.
The observer fixture runs in an isolated Java 21 JVM with JNI checking enabled.

Live integration with a running Minecraft instance still needs an in-game smoke
test, including world changes, resource reloads, busy lighting updates, proxy
server transitions, and coexistence with other connection handlers.

## Source provenance and compatibility

Adapted from the user-supplied
`KuroPlus-PrimeChunkFinder-PlayerBypass-source.zip`, SHA-256
`c755498bbd837958774ad5c4aa27dbc2d8d03495fb7b5c8c745e07766f2083ae`.
All eight extracted Java source hashes matched the archive manifest.
The extracted sources identify Minecraft 26.1.2 and Java 25 and contain
incomplete decompiler output, notably `PinpointSession.tick`. This port
reconstructs the runtime/session flow for the native client; it does not compile
or ship the incomplete Java extraction or the KuroPlus GUI framework.

Additional intermediary names were checked against the
[Yarn 1.21.11 build 6 mapping artifact](https://maven.fabricmc.net/net/fabricmc/yarn/1.21.11+build.6/yarn-1.21.11+build.6-v2.jar),
SHA-256 `e8112359716235dc4fd7f0bd4a6162fd728e0d1067d9fa02f289edaaccd37718`.
