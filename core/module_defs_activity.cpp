// Native ports of the two activity modules supplied in the KuroPlus source extraction.
#include "core/module.h"
#include "core/behaviors.h"
#include "core/theme.h"

namespace grinch {
std::unique_ptr<Behavior> makePrimeChunkFinder();
std::unique_ptr<Behavior> makePlayerBypass();

void register_activity_modules(ModuleManager& mm) {
  Behavior::registerBehavior("prime-chunk-finder", makePrimeChunkFinder);
  Behavior::registerBehavior("player-bypass", makePlayerBypass);
  if (!mm.byId("prime-chunk-finder")) mm.add(Module("prime-chunk-finder", "Prime Chunk Finder",
    "Marks light and redstone changes below Y 0 in the Overworld and at any build height in the End.", Category::Utility,
    Behavior::create("prime-chunk-finder"), {
      Setting::Bool("prime-chunk-finder-tracers", "Tracers", true, "Draw a line to each flagged chunk"),
      Setting::Bool("prime-chunk-finder-sound", "Sound", true, "Play a local notification sound on a new detection"),
      Setting::Bool("prime-chunk-finder-chat", "Chat Alert", true, "Show coordinates in local chat; never sends them to the server"),
      Setting::Bool("prime-chunk-finder-popup", "Pop-Up", true, "Use client notifications for new activity"),
      Setting::Bool("prime-chunk-finder-status", "Status HUD", true, "Show the current scanner state"),
      Setting::Bool("prime-chunk-finder-theme", "Theme Color", true, "Use the current GUI accent"),
      Setting::Color("prime-chunk-finder-color", "Color", theme::ACCENT),
      Setting::Float("prime-chunk-finder-radius", "Scan Radius", 8, 2, 16, 1, 0, "Read only already-loaded chunks within this many chunks"),
      Setting::Float("prime-chunk-finder-budget", "Scan Budget", 4, 1, 16, 1, 0, "Maximum chunks sampled per logic tick"),
      Setting::Float("prime-chunk-finder-height", "Marker Height", 63.02f, -64, 320, .1f, 1),
      Setting::Float("prime-chunk-finder-retention", "Marker Memory", 30, 1, 120, 1, 0, "Minutes to display the most recent evidence")
    }));
  if (!mm.byId("player-bypass")) mm.add(Module("player-bypass", "Player Bypass",
    "Estimates possible activity from received entity IDs and spatial clues. Estimates are not confirmed player positions.",
    Category::Visual, Behavior::create("player-bypass"), {
      Setting::Float("player-bypass-min-age", "Min Age", 10, 3, 600, 1, 0, "Minimum estimated age in seconds; uses entity ID gaps, not client tickCount"),
      Setting::Float("player-bypass-min-signs", "Min Signs", 2, 1, 10, 1, 0),
      Setting::Float("player-bypass-memory", "Memory", 15, 1, 120, 1, 0, "Retain evidence for this many minutes"),
      Setting::Bool("player-bypass-point-clues", "Packet Clues", true, "Mark received sound, storage, projectile and player-event clues; actor may be unknown"),
      Setting::Bool("player-bypass-survey", "Return Survey", true, "Guide a manual leave/return survey when a possible area is found"),
      Setting::Float("player-bypass-survey-away", "Survey Away", 20, 10, 60, 5, 0, "Seconds outside the assumed simulation range"),
      Setting::Float("player-bypass-simulation", "Survey Sim Dist", 6, 3, 16, 1, 0, "Assumed server simulation distance, not a measured value"),
      Setting::Key("player-bypass-repeat-survey", "Repeat Survey", 0, "Restart the current survey from a different direction"),
      Setting::Bool("player-bypass-pinpoint", "Pinpoint", true, "Run the bounded entity-ID age ranking solver"),
      Setting::Key("player-bypass-next-area", "Next Area", 0, "Cycle the area used by the refinement card"),
      Setting::Bool("player-bypass-status", "Status HUD", true, "Show the draggable activity and refinement card"),
      Setting::Bool("player-bypass-mini-map", "Mini-Map", true, "Show candidate chunks and the observation guide"),
      Setting::Bool("player-bypass-guide", "Guide Arrow", true),
      Setting::Bool("player-bypass-flight-circle", "Flight Circle", true, "Draw the sampling circle; movement remains manual"),
      Setting::Enum("player-bypass-chunk-mode", "Chunk Mode", {"2D", "3D"}, 0),
      Setting::Bool("player-bypass-area", "Chunk Area", true),
      Setting::Bool("player-bypass-beam", "Beam", true),
      Setting::Bool("player-bypass-tracers", "Tracers", true),
      Setting::Bool("player-bypass-labels", "Labels", true),
      Setting::Bool("player-bypass-mark-clues", "Mark Clues", false),
      Setting::Bool("player-bypass-waypoints", "Auto Waypoints", true, "Keep local find markers for this world session"),
      Setting::Bool("player-bypass-chat", "Chat", true, "Write estimates to local chat only"),
      Setting::Bool("player-bypass-popup", "Pop-Up", true),
      Setting::Bool("player-bypass-sound", "Sound", true),
      Setting::Bool("player-bypass-theme", "Theme Color", true),
      Setting::Color("player-bypass-color", "Color", theme::ACCENT),
      Setting::Float("player-bypass-height", "Height", 64, -64, 320, 1, 0, "Display plane only; the estimate does not determine Y"),
      Setting::Bool("player-bypass-auto-tp", "Auto TP", false, "Opt-in: run the configured command after an empty scan"),
      Setting::Bool("player-bypass-fly-mode", "Fly Mode", true, "Keep collecting evidence while you move between loaded chunks"),
      Setting::Bool("player-bypass-stop-on-find", "Stop on Find", true),
      Setting::Str("player-bypass-tp-command", "TP Command", "/rtp", "Single slash command, maximum 128 characters"),
      Setting::Float("player-bypass-tp-delay", "TP Delay", 3, 1, 30, .5f, 1),
      Setting::Float("player-bypass-tp-timeout", "TP Timeout", 8, 2, 30, 1, 0),
      Setting::Float("player-bypass-max-rtps", "Max RTPs", 10, 0, 500, 1, 0, "Maximum commands per activation; 0 means unlimited, with a 10-second minimum interval"),
      Setting::Str("player-bypass-menu-item", "Menu Item", "", "Optional container item name to click after the command"),
      Setting::Bool("player-bypass-debug", "Debug Logs", false, "Write a periodic local summary without flooding chat")
    }));
}
} // namespace grinch
