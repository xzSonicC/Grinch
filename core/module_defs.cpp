// Core module and setting definitions.
#include "core/module.h"
#include "core/behaviors.h"

namespace grinch {

void register_builtin_modules(ModuleManager& mm) {
  mm.add(Module("auto-clicker", "Auto Clicker", "", Category::Combat, Behavior::create("auto-clicker"), {
  Setting::Enum("auto-clicker-mode","Mode",{"Legit","Blatant","Adaptive","Ghost","Interval"}, 3, "Ghost clicks humanized on its own; Interval clicks at a fixed rate for farms. Legit / Blatant / Adaptive click while you hold left click"),
  Setting::Bool("auto-clicker-butterfly","Butterfly",false, "Simulate butterfly clicking"),
  Setting::Bool("auto-clicker-weapons-only","Weapon Only",false, "Only clicks while holding a sword or axe."),
  Setting::Bool("auto-clicker-block-break","Block break",false, "Pause clicking to allow breaking blocks"),
  Setting::Bool("auto-clicker-inventory","Inventory",false, "Click while inside your inventory - requires you to hold SHIFT"),
  Setting::Bool("auto-clicker-easy-refill","Easy refill",false, "Higher CPS in inventory to make refilling as fast as possible"),
  Setting::Bool("auto-clicker-delay-first-hit","Delay first hit",false, "Commonly known as 'hit selecting', this waits for you to get hit before starting to auto click"),
  Setting::Enum("auto-clicker-block-hit-mode","Block hit mode",{"Disabled","Normal","Adaptive"}, 0, "Mode to use for block hitting, smart will time your blocks to ensure the best combo"),
  Setting::Bool("auto-clicker-block-require-hold","Block require hold",true, "Require the right mouse button to be held to block hit"),
  Setting::Float("auto-clicker-cps","CPS",17.9f, 1.0f, 25.0f, 0.1f, 1, "Amount of clicks per second the auto clicker will aim to click at")
  }));
  mm.add(Module("shield-breaker-2", "Shield Breaker 2", "When a hit lands on a raised shield, attribute swaps to your axe and back: your weapon's damage, the axe's shield break", Category::Combat, Behavior::create("shield-breaker-2"), {
  Setting::Float("shield-breaker-2-fail-chance","Fail Chance",5.0f, 0.0f, 100.0f, 1.0f, 0, "Chance to do nothing on a blocked hit (%)."),
  Setting::Float("shield-breaker-2-hit-delay-min","Hit Delay min",20.0f, 0.0f, 300.0f, 1.0f, 0, "Waits a random time in this range after the blocked hit before the axe swap and hit (ms)."),
  Setting::Float("shield-breaker-2-hit-delay-max","Hit Delay max",60.0f, 0.0f, 300.0f, 1.0f, 0, "Waits a random time in this range after the blocked hit before the axe swap and hit (ms)."),
  Setting::Float("shield-breaker-2-swap-back-delay-min","Swap Back Delay min",10.0f, 0.0f, 200.0f, 1.0f, 0, "Holds the axe for a random time in this range after the hit (ms). 0 swaps back in the same instant."),
  Setting::Float("shield-breaker-2-swap-back-delay-max","Swap Back Delay max",40.0f, 0.0f, 200.0f, 1.0f, 0, "Holds the axe for a random time in this range after the hit (ms). 0 swaps back in the same instant."),
  Setting::Float("shield-breaker-2-cooldown-min","Cooldown min",400.0f, 0.0f, 3000.0f, 1.0f, 0, "Waits a random time in this range before the next attribute swap (ms)."),
  Setting::Float("shield-breaker-2-cooldown-max","Cooldown max",700.0f, 0.0f, 3000.0f, 1.0f, 0, "Waits a random time in this range before the next attribute swap (ms)."),
  }));
  mm.add(Module("shield-breaker-3", "Shield Breaker 3", "Swaps to an axe before your hit lands (your click, Triggerbot or Auto Clicker), so that hit breaks the shield, then swaps back", Category::Combat, Behavior::create("shield-breaker-3"), {
  Setting::Float("shield-breaker-3-fail-chance","Fail Chance",0.0f, 0.0f, 100.0f, 1.0f, 0, "Chance a click on a shield stays a normal hit (%)."),
  Setting::Float("shield-breaker-3-swap-back-delay-min","Swap Back Delay min",100.0f, 0.0f, 500.0f, 1.0f, 0, "Waits a random time in this range before swapping back, once you release the attack key (ms)."),
  Setting::Float("shield-breaker-3-swap-back-delay-max","Swap Back Delay max",200.0f, 0.0f, 500.0f, 1.0f, 0, "Waits a random time in this range before swapping back, once you release the attack key (ms)."),
  Setting::Float("shield-breaker-3-stun-chance","Stun Chance",75.0f, 0.0f, 100.0f, 1.0f, 0, "Chance of a second hit right after the shield breaks (%). 0 turns it off."),
  Setting::Float("shield-breaker-3-stun-delay-min","Stun Delay min",50.0f, 0.0f, 300.0f, 1.0f, 0, "Waits a random time in this range between the shield break and the stun hit (ms)."),
  Setting::Float("shield-breaker-3-stun-delay-max","Stun Delay max",150.0f, 0.0f, 300.0f, 1.0f, 0, "Waits a random time in this range between the shield break and the stun hit (ms)."),
  Setting::Float("shield-breaker-3-max-hold","Max Hold",600.0f, 100.0f, 2000.0f, 10.0f, 0, "Swaps back if the shield is still up this long after your click (ms)."),
  }));
  mm.add(Module("triggerbot", "Triggerbot", "", Category::Combat, Behavior::create("triggerbot"), {
  Setting::Enum("triggerbot-mode","Mode",{"Legit","Blatant"}, 0, "Mode to use for the triggerbot, legit is recommended on servers with an anti-cheat"),
  Setting::Bool("triggerbot-ignore-while-clicking","Ignore while clicking",false, "Don't fire while you're already clicking (ignored with Require Left Click)"),
  Setting::Bool("triggerbot-require-fall","Require fall",false, "Only click while falling"),
  Setting::Bool("triggerbot-skip-shielding","Skip Shielding",false, "Waits while the target holds a shield up (an axe still hits). Off = hit the shield, so Shield Breaker On Hit can swap to your axe"),
  Setting::Bool("triggerbot-auto-crit","Auto crit",false, "While not on ground, the triggerbot will wait until you can crit before attacking"),
  }));
  mm.add(Module("reach", "Reach", "", Category::Combat, Behavior::create("reach"), {
  Setting::Bool("reach-vertical-check","Vertical check",false, "Only apply reach if they are not on the same y-level as you"),
  Setting::Bool("reach-sprint-check","Sprint check",false, "Only apply reach if you are sprinting"),
  Setting::Float("reach-min-range","Min range",3.66f, 3.0f, 6.0f, 0.01f, 2, "Minimum range of the reach"),
  Setting::Float("reach-max-range","Max range",4.6f, 3.0f, 6.0f, 0.01f, 2, "Maximum range of the reach"),
  Setting::Bool("reach-combo-mode","Combo mode",false, "Only apply reach in a combo"),
  Setting::Float("reach-max-hits","Max hits",4.0f, 0.0f, 10.0f, 1.0f, 0, "Maximum hits in a combo to apply reach for, set to 0 to disable"),
  Setting::Float("reach-backtrack-ticks","Backtrack ticks",0.0f, 0.0f, 5.0f, 1.0f, 0, "Amount of ticks to backtrack the player by"),
  Setting::Bool("reach-backtrack-require-chase","Backtrack require chase",false, "Only apply backtrack when the opponent is moving away from you"),
  Setting::Bool("reach-show-backtrack","Show backtrack",false, "Show the players backtracked positions"),
  Setting::Float("reach-hitboxes","Hitboxes",0.2f, 0.0f, 1.0f, 0.01f, 2, "Expand the player's hitbox to make it easier to hit them")
  }));
  mm.add(Module("backtrack", "Backtrack", "", Category::Combat, Behavior::create("backtrack"), {
  Setting::Bool("backtrack-weapons-only","Weapon Only",false, "Only lag while holding a weapon"),
  Setting::Bool("backtrack-require-click","Require click",false, "Only lag while clicking"),
  Setting::Float("backtrack-delay","Delay",10.0f, 10.0f, 250.0f, 1.0f, 0, "Delay in milliseconds to lag"),
  Setting::Float("backtrack-min-range","Min range",0.0f, 0.0f, 6.0f, 0.01f, 2, "Minimum range to lag in")
  }));
  mm.add(Module("sprint-reset", "Sprint Reset", "", Category::Combat, Behavior::create("sprint-reset"), {
  Setting::Enum("sprint-reset-mode","Mode",{"W-Tap","S-Tap","Sneak","No stop"}, 0, "Method of resetting sprint"),
  Setting::Bool("sprint-reset-weapons-only","Weapons only",false, "Only reset sprint when attacking with a weapon"),
  Setting::Float("sprint-reset-delay","Delay",0.0f, 0.0f, 250.0f, 1.0f, 0, "Delay (in milliseconds) before resetting sprint")
  }));
  mm.add(Module("aim-assist", "Aim Assist", "", Category::Combat, Behavior::create("aim-assist"), {
  Setting::Enum("aim-assist-target-type","Target type",{"Players","Entities","All"}, 0, "Type of enemies to target"),
  Setting::Enum("aim-assist-target-mode","Target mode",{"Center","Adaptive"}, 0, "Targeting mode, adaptive will target the best point on the player to increase range"),
  Setting::Bool("aim-assist-weapons-only","Weapon Only",false, "Only aim while holding a weapon"),
  Setting::Bool("aim-assist-require-click","Require click",false, "Only aim if you're clicking"),
  Setting::Bool("aim-assist-check-block-break","Check block break",false, "Don't aim while clicking a block"),
  Setting::Bool("aim-assist-lock-target","Lock target",false, "Lock onto the target, only resetting if you release your mouse button"),
  Setting::Bool("aim-assist-target-invisibles","Target invisibles",false, "Aim at invisible players"),
  Setting::Bool("aim-assist-disable-in-range","Disable in range",false, "Stop aiming when you're in range of the target"),
  Setting::Bool("aim-assist-visibility-check","Visibility check",false, "Don't aim to players hidden by blocks"),
  Setting::Float("aim-assist-speed","Speed",50.0f, 0.1f, 100.0f, 1.0f, 0, "How fast the aim moves to the target. 100 = near-instant"),
  Setting::Bool("aim-assist-vertical","Vertical",false, "Aim vertically, disable to just do horizontal aiming"),
  Setting::Float("aim-assist-vertical-speed","Vertical speed",50.0f, 0.0f, 100.0f, 1.0f, 0, "Vertical speed of the aim assist (same scale as Speed)"),
  Setting::Float("aim-assist-range","Range",5.0f, 0.0f, 10.0f, 0.1f, 1, "Considers targets within this distance (blocks)."),
  Setting::Float("aim-assist-fov","Fov",90.0f, 0.1f, 360.0f, 1.0f, 0, "Considers targets within this view angle (degrees). 360 = full sphere, allowing flicks behind you."),
  Setting::Float("aim-assist-min-fov","Min FOV",0.0f, 0.0f, 45.0f, 1.0f, 0, "Minimum angle to aim at the target (in degrees)")
  }));
  mm.add(Module("hit-select", "Hit Select", "", Category::Combat, Behavior::create("hit-select"), {
  Setting::Float("hit-select-fake-swing","Fake swing",82.0f, 0.0f, 500.0f, 1.0f, 0, "While a hit is held back, swing like a real click every this many ms (0 = off). Everyone sees it, and each swing empties your attack charge")
  }));
  mm.add(Module("velocity", "Velocity", "", Category::Combat, Behavior::create("velocity"), {
  Setting::Enum("velocity-mode","Mode",{"Standard","Legit"}, 0, "Type of velocity to use, legit ignores horizontal, kite, and delay sliders"),
  Setting::Bool("velocity-require-target","Require target",false, "Only apply velocity if you're facing a player"),
  Setting::Bool("velocity-require-click","Require click",false, "Only apply velocity if you're clicking"),
  Setting::Bool("velocity-require-sprint","Require sprint",false, "Only apply velocity while sprinting"),
  Setting::Bool("velocity-first-hit-only","First hit only",false, "Only apply velocity if you are not in a combo"),
  Setting::Float("velocity-chance","Chance",100.0f, 0.0f, 100.0f, 1.0f, 0, "Chance to apply velocity each time you are damaged"),
  Setting::Float("velocity-min-kite","Min kite",101.0f, 100.0f, 200.0f, 1.0f, 0, "Minimum velocity to apply when running from a player (as a percentage) - set to 100 to disable"),
  Setting::Float("velocity-max-kite","Max kite",101.0f, 100.0f, 200.0f, 1.0f, 0, "Maximum velocity to apply when running from a player (as a percentage) - set to 100 to disable")
  }));
  mm.add(Module("lag-range", "Lag Range", "", Category::Combat, Behavior::create("lag-range"), {
  Setting::Float("lag-range-weapons-only","Weapons only",62.0f, 1.0f, 1000.0f, 1.0f, 0, "Only lag while holding a weapon")
  }));
  mm.add(Module("misplace", "Misplace", "", Category::Combat, Behavior::create("misplace"), {
  Setting::Bool("misplace-disadvantage-mode","Disadvantage mode",false, "Move players further away from you to make them appear as they are cheating"),
  Setting::Float("misplace-min-range","Min range",0.99f, 0.0f, 3.0f, 0.01f, 2, "Minimum range to misplace players")
  }));
  mm.add(Module("hud", "HUD", "", Category::Visual, Behavior::create("hud"), {
  Setting::Bool("hud-logo","Logo",true, "Show the client logo"),
  Setting::Bool("hud-watermark","Watermark",true, "Show the client watermark"),
  Setting::Bool("hud-show-version","Show version",true, "Show the client version in the watermark"),
  Setting::Bool("hud-module-list","Module list",true, "Show a list of active modules"),
  Setting::Bool("hud-show-module-details","Show module details",false, "Show module details in the module list"),
  Setting::Bool("hud-show-binds","Show binds",false, "Show module binds in the module list"),
  Setting::Bool("hud-notifications","Notifications",true, "Show notifications when things happen"),
  Setting::Bool("hud-fps-counter","FPS counter",false, "Show an FPS counter"),
  Setting::Bool("hud-lower-case","Lower case",false, "HUD text is lower case"),
  Setting::Bool("hud-background","Background",true, "Show the HUD background"),
  Setting::Bool("hud-drop-shadow","Drop shadow",true, "Render a shadow behind the HUD (fancy only)"),
  Setting::Bool("hud-hide-combat","Hide combat",false, "Hide combat modules from the module list"),
  Setting::Bool("hud-hide-visuals","Hide visuals",false, "Hide visual modules from the module list"),
  Setting::Bool("hud-hide-movement","Hide movement",false, "Hide movement modules from the module list"),
  Setting::Bool("hud-hide-utility","Hide utility",false, "Hide utility modules from the module list"),
  Setting::Float("hud-scale","Scale",1.07f, 0.75f, 1.25f, 0.05f, 2, "Scale of the module list HUD"),
  Setting::Float("hud-module-scale","Module scale",0.89f, 0.75f, 1.25f, 0.05f, 2, "Scale of the module list HUD")
  }));
  mm.add(Module("heart-indicators-math", "Heart Indicators Math", "Works out each player's health itself from their gear and every hit, fire tick and fall they take, not from the game's health value", Category::Visual, Behavior::create("heart-indicators-math"), {
  Setting::Float("heart-indicators-math-regen","Natural Regen",0.25f, 0.0f, 2.0f, 0.05f, 2, "Health per second added back for natural healing. The game does not show an enemy's hunger, so this is an estimate: 0.25 is a player with a full hunger bar and no saturation."),
  Setting::Float("heart-indicators-math-unknown-hit","Unknown Hit",3.0f, 0.0f, 20.0f, 0.5f, 1, "Raw damage assumed for a source with no formula, such as a mob's hit."),
  Setting::Bool("heart-indicators-math-last-hit","Show Last Hit",true, "Shows what the last hit took, next to the bar."),
  Setting::Bool("heart-indicators-math-compare","Compare To Game",false, "Also shows the game's own value, to check the math on a server that sends real health."),
  }));
  mm.add(Module("name-tags", "Name Tags", "", Category::Visual, Behavior::create("name-tags"), {
  Setting::Float("name-tags-range","Range",0.0f, 0.0f, 64.0f, 1.0f, 0, "Maximum range to render name tags (in chunks) - set to 0 to render for all players"),
  Setting::Bool("name-tags-remove-default-tags","Remove player tags",true, "Remove the default name tag from players"),
  Setting::Bool("name-tags-distance-scaling","Distance scaling",false, "Scale the name tags the same as Minecraft does"),
  Setting::Bool("name-tags-invisibles","Invisibles",true, "Render name tags for invisible players"),
  Setting::Bool("name-tags-vanilla-tags","Vanilla tags",false, "Render the tags in the same style as Minecraft"),
  Setting::Bool("name-tags-override-name-color","Override name color",false, "Override the color of the player's name tag"),
  Setting::Bool("name-tags-team-color","Team Color",true, "Colors a player's name with their scoreboard team's color. Wins over Override name color; a friend stays green."),
  Setting::Bool("name-tags-health","Health",false, "Display the health next to the name tag"),
  Setting::Bool("name-tags-distance","Distance",false, "Display the distance next to the name tag"),
  Setting::Bool("name-tags-show-armour","Show armour",false, "Display the player's armour"),
  Setting::Bool("name-tags-show-held-item","Show held item",false, "Display the player's held item"),
  Setting::Bool("name-tags-show-enchants","Show enchants",false, "Display enchants on items")
  }));
  mm.add(Module("outlines", "Outlines", "", Category::Visual, Behavior::create("outlines"), {
  Setting::Float("outlines-thickness","Thickness",0.5f, 0.2f, 2.0f, 0.01f, 2, "Thickness of the outline"),
  Setting::Bool("outlines-enemy-color","Enemy color",false, "Override the color of enemies. Disable to use team colors"),
  Setting::Float("outlines-glow","Glow",10.0f, 1.0f, 20.0f, 0.1f, 1, "Add a glow around players")
  }));
  mm.add(Module("trajectories", "Trajectories", "", Category::Visual, Behavior::create("trajectories"), {
  Setting::Bool("trajectories-override-visual-colors","Override visual colors",false, "Override the color of other visual modules when you are targeting an entity"),
  Setting::Bool("trajectories-always-show-bow","Always show bow",false, "Always show the trajectory of a full bow shot while holding a bow"),
  Setting::Color("trajectories-close-color","Close color",0xFF00FF00u, "Color of the trajectory line near the player"),
  Setting::Color("trajectories-far-color","Far color",0xFFFF0000u, "Color of the trajectory line near the target"),
  Setting::Color("trajectories-bow-color","Bow color",0xFFFF00FFu, "Color of the trajectory line while pulling back a bow"),
  Setting::Enum("trajectories-indicator-type","Indicator type",{"Circle","Hitbox"}, 0, "Type of indicator to show for target blocks and entities"),
  Setting::Bool("trajectories-show-entity-hit","Show entity hit",true, "Show a marker at the target entity"),
  Setting::Bool("trajectories-show-block-hit","Show block hit",true, "Show a marker at the target block"),
  Setting::Bool("trajectories-show-arrows","Show arrows",false, "Show the trajectory of arrows that have been shot"),
  Setting::Bool("trajectories-show-fireballs","Show fireballs",false, "Show the trajectory of fireballs that have been shot")
  }));
  mm.add(Module("block-esp", "Block ESP", "Highlights selected blocks in loaded chunks", Category::Visual, Behavior::create("block-esp"), {
  Setting::Bool("block-esp-beds","Beds",false, "Draw ESP for beds"),
  Setting::Bool("block-esp-obsidian","Obsidian",false, "Draw ESP for Obsidian"),
  Setting::Bool("block-esp-ancient-debris","Ancient debris",true, "Draw ESP for ancient debris"),
  Setting::Bool("block-esp-emerald","Emerald",true, "Draw ESP for emerald ore"),
  Setting::Bool("block-esp-diamond","Diamond",true, "Draw ESP for diamond ore"),
  Setting::Bool("block-esp-gold","Gold",false, "Draw ESP for gold ore"),
  Setting::Bool("block-esp-iron","Iron",false, "Draw ESP for iron ore"),
  Setting::Bool("block-esp-redstone","Redstone",false, "Draw ESP for redstone ore"),
  Setting::Bool("block-esp-lapis","Lapis",false, "Draw ESP for lapis lazuli ore"),
  Setting::Bool("block-esp-quartz","Quartz",false, "Draw ESP for quartz ore"),
  Setting::Bool("block-esp-spawners","Spawners",true, "Draw ESP for spawners"),
  Setting::Bool("block-esp-chests","Chests",false, "Draw ESP for chests"),
  Setting::Bool("block-esp-portal","Portals",false, "Draw ESP for Nether and End portals"),
  Setting::Bool("block-esp-anchor","Respawn anchors",false),
  Setting::Bool("block-esp-coal","Coal",false),
  Setting::Bool("block-esp-copper","Copper",false),
  Setting::Bool("block-esp-nether-gold","Nether gold",false),
  Setting::Bool("block-esp-gilded","Gilded blackstone",false),
  Setting::Bool("block-esp-raw-blocks","Raw ore blocks",false),
  Setting::Bool("block-esp-tnt","TNT",false),
  Setting::Str("block-esp-custom","Custom blocks","", "Comma-separated registry IDs"),
  Setting::Float("block-esp-range","Range",48.0f, 1.0f, 128.0f, 1.0f, 0, "Scan radius in blocks"),
  Setting::Float("block-esp-max-y","Max Y",320.0f, -64.0f, 320.0f, 1.0f, 0, "Highest scanned Y. At 320, scan the full height"),
  Setting::Bool("block-esp-require-air","Require air",false, "Only show blocks with an adjacent air block"),
  Setting::Enum("block-esp-style","Style",{"Fill","Outline","Fill and Outline"}, 2, "Style of ESP to render"),
  Setting::Float("block-esp-fill-opacity","Fill opacity",0.18f, 0.05f, 0.6f, 0.01f, 2, "Opacity of filled faces"),
  Setting::Float("block-esp-thickness","Thickness",1.0f, 0.25f, 3.0f, 0.25f, 2, "Thickness of the ESP outline"),
  Setting::Bool("block-esp-tracers","Tracers",false, "Draw lines from the crosshair to found blocks"),
  Setting::Bool("block-esp-custom-color","Custom color",false, "Use one color for all blocks"),
  Setting::Color("block-esp-color","Color",0xFFFF3030u, "Override block colors")
  }));
  mm.add(Module("radar", "Radar", "", Category::Visual, Behavior::create("radar"), {
  Setting::Enum("radar-target-type","Target type",{"Players","Entities","All"}, 0, "Type of entities to target"),
  Setting::Float("radar-distance","Distance",128.0f, 1.0f, 128.0f, 1.0f, 0, "Distance for the radar to scan"),
  Setting::Float("radar-scale","Scale",1.26f, 0.75f, 2.0f, 0.05f, 2, "Scale of the radar"),
  Setting::Bool("radar-fireballs","Fireballs",false, "Show fireballs on the radar"),
  Setting::Bool("radar-enemy-color","Enemy color",false, "Override the color of enemies. Disable to use team colors")
  }));
  mm.add(Module("inventory-hud", "Inventory", "Shows the items in your inventory on screen", Category::Visual, Behavior::create("inventory-hud"), {
  Setting::Float("inventory-hud-scale","Scale",1.0f, 0.6f, 2.0f, 0.05f, 2, "Size of the inventory"),
  Setting::Bool("inventory-hud-hotbar","Show hotbar",false, "Also show your hotbar under the inventory")
  }));
  mm.add(Module("target-info", "Target Info", "Shows the player you are fighting: health, armor and distance", Category::Visual, Behavior::create("target-info"), {
  Setting::Float("target-info-scale","Scale",1.0f, 0.6f, 2.0f, 0.05f, 2, "Size of the panel")
  }));
  mm.add(Module("duel-info", "Duel Info", "Compares your fight so far: sword hits landed and potions thrown, you against them", Category::Visual, Behavior::create("duel-info"), {
  Setting::Float("duel-info-scale","Scale",1.0f, 0.6f, 2.0f, 0.05f, 2, "Size of the panel")
  }));
  mm.add(Module("freelook", "Freelook", "", Category::Visual, Behavior::create("freelook"), {
  Setting::Key("freelook-key","Key",0, "Hold this key to freely look around"),
  Setting::Float("freelook-distance","Distance",1.0f, 0.5f, 2.0f, 0.1f, 1, "Distance multiplier for free-looking"),
  Setting::Bool("freelook-view-clip","View clip",false, "Clips through blocks while free-looking"),
  Setting::Bool("freelook-restrict-pitch","Restrict pitch",true, "Prevent your screen going upside down while free-looking")
  }));
  mm.add(Module("target-indicator", "Target Indicator", "", Category::Visual, Behavior::create("target-indicator"), {
  Setting::Bool("target-indicator-show-indicator","Show indicator",false, "Render an indicator at the current target"),
  Setting::Enum("target-indicator-type","Type",{"Ring","Circle"}, 0, "Type of indicator to render"),
  Setting::Bool("target-indicator-override-visual-colors","Override visual colors",false, "Override the color of other visual modules when they are the target")
  }));
  mm.add(Module("chat", "Chat", "", Category::Visual, Behavior::create("chat"), {
  Setting::Key("chat-key","Key",0, "Key bind to open the chat"),
  Setting::Enum("chat-position","Position",{"Left","Right"}, 0, "Position of the chat"),
  Setting::Bool("chat-notifications","Notifications",true, "Show notifications for unread messages"),
  Setting::Float("chat-scale","Scale",1.0f, 0.75f, 1.75f, 0.05f, 2, "Scale of the chat"),
  Setting::Float("chat-text-size","Text size",1.0f, 0.75f, 1.25f, 0.05f, 2, "Size of the text")
  }));
  mm.add(Module("player-esp", "Player ESP", "", Category::Visual, Behavior::create("player-esp"), {
  Setting::Float("player-esp-range","Range",12.0f, 0.0f, 64.0f, 1.0f, 0, "Maximum range to render the ESP (in chunks) - set to 0 to render for all players"),
  Setting::Bool("player-esp-invisibles","Invisibles",true, "Render ESP for invisible players"),
  Setting::Bool("player-esp-box","Box",true, "Draw a box around the player"),
  Setting::Bool("player-esp-box-color","Box color",false, "Color of the ESP box for enemies"),
  Setting::Enum("player-esp-box-mode","Box mode",{"2D fill","2D outline","3D fill","3D outline"}, 0, "Type of box to render around the player"),
  Setting::Float("player-esp-box-rounding","Box rounding",0.0f, 0.0f, 1.0f, 0.01f, 2, "Rounding of the 2D ESP box"),
  Setting::Float("player-esp-box-thickness","Box thickness",0.5f, 0.2f, 2.0f, 0.01f, 2, "Thickness of the ESP box"),
  Setting::Bool("player-esp-health-bar","Health bar",false, "Add a bar on the side of the 2D box indicating the player's health"),
  Setting::Bool("player-esp-show-armour","Show armour",false, "Display the player's armour"),
  Setting::Bool("player-esp-show-held-item","Show held item",false, "Display the player's held item"),
  Setting::Bool("player-esp-show-enchants","Show enchants",false, "Display enchants on items"),
  Setting::Bool("player-esp-skeleton","Skeleton",false, "Draw the skeleton of the player")
  }));
  mm.add(Module("chams", "Chams", "", Category::Visual, Behavior::create("chams"), {
  Setting::Bool("chams-through-blocks","Through blocks",true, "Show players through blocks"),
  Setting::Bool("chams-colored-models","Colored models",true, "Change the color of the player models"),
  Setting::Bool("chams-enemy-color","Enemy color",false, "Override the color of enemies. Disable to use team colors")
  }));
  mm.add(Module("fireballs", "Fireballs", "", Category::Visual, Behavior::create("fireballs"), {
  Setting::Enum("fireballs-mode","Mode",{"Arrow","Indicator"}, 0, "Style of arrows to render"),
  Setting::Bool("fireballs-warning-text","Warning text",true, "Render tracers for invisible players"),
  Setting::Color("fireballs-color","Color",0xFFFF0000u, "Color of the arrows and text"),
  Setting::Float("fireballs-scale","Scale",0.0f, 0.0f, 2.0f, 0.1f, 1, "Scale of the arrows")
  }));
  mm.add(Module("item-esp", "Item ESP", "", Category::Visual, Behavior::create("item-esp"), {
  Setting::Enum("item-esp-mode","Mode",{"Fill","Outline"}, 0, "Type of ESP to render"),
  Setting::Float("item-esp-range","Range",0.0f, 0.0f, 64.0f, 1.0f, 0, "Maximum radius for the ESP (in chunks). Set to 0 to draw ESP for all items"),
  Setting::Bool("item-esp-show-stack-size","Show stack size",true, "Draw the stack sizes"),
  Setting::Bool("item-esp-emeralds","Emeralds",true, "Draw ESP for emeralds"),
  Setting::Bool("item-esp-diamonds","Diamonds",true, "Draw ESP for diamonds"),
  Setting::Bool("item-esp-gold-ingots","Gold ingots",true, "Draw ESP for gold ingots"),
  Setting::Bool("item-esp-iron-ingots","Iron ingots",true, "Draw ESP for iron ingots"),
  Setting::Bool("item-esp-golden-apples","Golden apples",true, "Draw ESP for golden apples"),
  Setting::Bool("item-esp-weapons","Weapons",true, "Draw ESP for weapons")
  }));
  mm.add(Module("bed-plates", "Bed Plates", "", Category::Visual, Behavior::create("bed-plates"), {

  }));
  mm.add(Module("tracers", "Tracers", "", Category::Visual, Behavior::create("tracers"), {
  Setting::Enum("tracers-mode","Mode",{"Line","Arrow","Indicator"}, 0, "Style of tracers to render"),
  Setting::Float("tracers-range","Range",0.0f, 0.0f, 64.0f, 1.0f, 0, "Maximum range to render the tracers (in chunks) - set to 0 to render for all players"),
  Setting::Bool("tracers-invisibles","Invisibles",true, "Render tracers for invisible players"),
  Setting::Bool("tracers-off-screen-only","Off screen only",false, "Only show tracers for players that are not on your screen"),
  Setting::Bool("tracers-flash-in-range","Flash in range",false, "Make the tracer arrows flash when the player is nearby"),
  Setting::Bool("tracers-distance-color","Distance color",false, "Use the distance of the players to determine the colors, green = further away, red = closer"),
  Setting::Bool("tracers-enemy-color","Enemy color",false, "Override the color of enemies. Disable to use team colors"),
  Setting::Float("tracers-scale","Scale",0.0f, 0.0f, 2.0f, 0.1f, 1, "Scale of the tracer arrows. Does not effect 'Line' mode")
  }));
  mm.add(Module("bridge-assist", "Bridge Assist", "", Category::Movement, Behavior::create("bridge-assist"), {
  Setting::Enum("bridge-assist-mode","Mode",{"Legit","Blatant"}, 0, "Bridge assist mode - blatant is more of a safe-walk, while legit is more of a sneak assist"),
  Setting::Bool("bridge-assist-require-sneak","Require sneak",false, "Only activate while the sneak button is pressed"),
  Setting::Bool("bridge-assist-ground-check","Ground check",false, "Only activate while on the ground"),
  Setting::Float("bridge-assist-edge-offset","Edge offset",0.2f, 0.0f, 0.3f, 0.01f, 2, "Distance from the edge of the block before sneaking. Lower values will be less blatant")
  }));
  mm.add(Module("strafe", "Strafe", "", Category::Movement, Behavior::create("strafe"), {
  Setting::Key("strafe-strafe-key","Strafe key",0, "Hold this to strafe, set to none to have it always active"),
  Setting::Bool("strafe-weapons-only","Weapons only",false, "Only activate while holding a weapon"),
  Setting::Bool("strafe-require-click","Require click",false, "Only activate while pressing left mouse"),
  Setting::Bool("strafe-combo-mode","Combo mode",false, "Only activate after first hit"),
  Setting::Float("strafe-distance","Distance",3.0f, 2.0f, 6.0f, 0.1f, 1, "Distance to keep the opponent at")
  }));
  mm.add(Module("timer", "Timer", "", Category::Movement, Behavior::create("timer"), {
  Setting::Key("timer-freeze-key","Freeze key",0, "Bind to use to freeze your game"),
  Setting::Bool("timer-require-movement","Require movement",false, "Only apply timer while moving"),
  Setting::Bool("timer-require-fall","Require fall",false, "Only apply timer while falling"),
  Setting::Bool("timer-require-damage","Require damage",false, "Only apply timer when you get damaged"),
  Setting::Bool("timer-require-lag","Require lag",false, "Only apply timer while lagging with Fake Lag"),
  Setting::Float("timer-speed","Speed",1.0f, 0.1f, 5.0f, 0.01f, 2, "Speed to set the game speed to")
  }));
  mm.add(Module("fake-lag", "Fake Lag", "", Category::Movement, Behavior::create("fake-lag"), {
  Setting::Key("fake-lag-lag-key","Lag key",0, "Blocks packets while key is pressed, proximity and anti-combo modes & static delay ignores this"),
  Setting::Enum("fake-lag-mode","Mode",{"Static","Hold","Toggle","Proximity","Anti-Combo"}, 0, "Mode to use for fake lag, proximity starts lagging when you are near a player, and stops if you get hit. Anti-Combo starts lagging when you are getting combo'd to break the combo. Static ignores the lag key, and always increases latency by the configured value"),
  Setting::Bool("fake-lag-flush-on-hit","Flush on hit",false, "Send all pending packets when you attack a player"),
  Setting::Bool("fake-lag-flush-on-damage","Flush on damage",true, "Send all pending packets when you get hit"),
  Setting::Bool("fake-lag-weapons-only","Weapons only",false, "Only choke while holding weapons"),
  Setting::Bool("fake-lag-legit-mode","Legit mode",false, "Pulses the lag to make it seem like you just have a bad connection"),
  Setting::Bool("fake-lag-bidirectional","Bidirectional",false, "Lag both inbound and outbound packets instead of just outbound"),
  Setting::Bool("fake-lag-breadcrumbs","Breadcrumbs",false, "Display a trail behind you as you move while lagging"),
  Setting::Float("fake-lag-limit","Limit",59.0f, 1.0f, 200.0f, 1.0f, 0, "Limit (in ticks) of how long you can lag for")
  }));
  mm.add(Module("sprint", "Sprint", "", Category::Movement, Behavior::create("sprint"), {

  }));
  mm.add(Module("anti-bot", "Anti-Bot", "", Category::Utility, Behavior::create("anti-bot"), {
  Setting::Bool("anti-bot-always-invisible","Always invisible",false, "Flag players who have never been visible as bots"),
  Setting::Bool("anti-bot-always-stationary","Always stationary",false, "Flag players who have not moved as bots"),
  Setting::Bool("anti-bot-never-on-ground","Never on ground",false, "Flag players who have never been on ground as bots"),
  Setting::Bool("anti-bot-not-in-player-list","Not in player list",false, "Flag players not in the player list as bots"),
  Setting::Bool("anti-bot-ignore-for-visuals","Ignore for visuals",false, "Ignore bots for visual modules")
  }));
  mm.add(Module("chest-stealer", "Chest Stealer", "", Category::Utility, Behavior::create("chest-stealer"), {
  Setting::Bool("chest-stealer-real-inputs","Real inputs",false, "Use real mouse and keyboard inputs to steal from chests"),
  Setting::Bool("chest-stealer-check-title","Check title",true, "Check the title of the chest to make sure it's a chest"),
  Setting::Float("chest-stealer-speed","Speed",4.0f, 0.0f, 10.0f, 1.0f, 0, "How fast items should be taken out of chests"),
  Setting::Float("chest-stealer-max-blocks","Max blocks",64.0f, 0.0f, 200.0f, 1.0f, 0, "Maximum amount of blocks to steal from a chest")
  }));
  mm.add(Module("fast-place", "Fast Place", "", Category::Utility, Behavior::create("fast-place"), {

  }));
  mm.add(Module("block-in", "Block-in", "", Category::Utility, Behavior::create("block-in"), {
  Setting::Key("block-in-key","Key",0, "Key bind to trigger block-in"),
  Setting::Bool("block-in-bed-finder","Bed finder",false, "Find the closest bed and block-in towards it"),
  Setting::Bool("block-in-center-crosshair","Center crosshair",true, "Aim towards the nearest bed or back to where you were aiming if no bed is found"),
  Setting::Bool("block-in-lock-input","Lock input",false, "Disallow pressing of movement keys while blocking in"),
  Setting::Float("block-in-speed","Speed",15.0f, 1.0f, 100.0f, 1.0f, 0, "Speed of aiming towards blocks"),
  Setting::Float("block-in-place-delay","Place delay",2.0f, 0.0f, 10.0f, 1.0f, 0, "Delay for placing blocks")
  }));
  mm.add(Module("auto-soup", "Auto Soup", "", Category::Utility, Behavior::create("auto-soup"), {
  Setting::Enum("auto-soup-mode","Mode",{"Automatic","Manual"}, 0, "Automatic mode will automatically use soups when required, manual mode requires the key to be pressed"),
  Setting::Key("auto-soup-key","Key",0, "Bind to trigger manual mode"),
  Setting::Bool("auto-soup-drop-bowls","Drop bowls",true, "Drop bowls after using a soup"),
  Setting::Float("auto-soup-min-health","Min health",13.0f, 1.0f, 20.0f, 1.0f, 0, "Health threshold to use soups, set to 20 to allow any health value. Default is 13 (7 hearts)")
  }));
  mm.add(Module("macros", "Macros", "", Category::Utility, Behavior::create("macros"), {
  Setting::Key("macros-projectile","Projectile",0, "Key to trigger the projectile macro. Set to none to disable the projectile macro"),
  Setting::Key("macros-pearl","Pearl",0, "Key to trigger the pearl macro. Set to none to disable the pearl macro"),
  Setting::Key("macros-golden-head","Golden head",0, "Key to trigger the golden head macro. Set to none to disable the golden head macro"),
  Setting::Key("macros-golden-apple","Golden apple",0, "Key to trigger the golden apple macro. Set to none to disable the golden apple macro"),
  Setting::Key("macros-health-potion","Health potion",0, "Key to trigger the health potion macro. Set to none to disable the health potion macro"),
  Setting::Float("macros-min-health","Min health",19.0f, 1.0f, 20.0f, 1.0f, 0, "Health threshold to trigger the health potion macro, set to 20 to allow any health value. Default is 13 (7 hearts)"),
  Setting::Float("macros-rod","Rod",150.0f, 0.0f, 500.0f, 1.0f, 0, "Key to trigger the rod macro. Set to none to disable the rod macro")
  }));
  mm.add(Module("auto-item", "Auto Item", "", Category::Utility, Behavior::create("auto-item"), {
  Setting::Bool("auto-item-require-sneak","Require sneak",false, "Only switch tools while sneaking"),
  Setting::Float("auto-item-delay","Delay",0.0f, 0.0f, 10.0f, 1.0f, 0, "Delay (in ticks) after starting to break a block before switching to the right tool"),
  Setting::Bool("auto-item-auto-tool","Auto tool",false, "Automatically select the best tool when breaking blocks"),
  Setting::Bool("auto-item-auto-sword","Auto sword",false, "Automatically select the best sword when attacking entities"),
  Setting::Bool("auto-item-auto-axe","Auto axe",false, "Automatically switch to your axe if your opponent is blocking"),
  Setting::Bool("auto-item-auto-lava","Auto lava",false, "Automatically place lava on players if holding a lava bucket"),
  Setting::Bool("auto-item-auto-water","Auto water",false, "Automatically places water below you when you are on fire"),
  Setting::Float("auto-item-water-speed","Water speed",6.1f, 1.0f, 10.0f, 0.1f, 1, "Speed at which to place the water"),
  Setting::Float("auto-item-auto-shield","Auto shield",460.0f, 50.0f, 1000.0f, 1.0f, 0, "Automatically block with your shield after attacking for a certain duration")
  }));
  mm.add(Module("right-clicker", "Right Clicker", "", Category::Utility, Behavior::create("right-clicker"), {
  Setting::Bool("right-clicker-blocks-only","Blocks only",true, "Only right click when holding blocks"),
  Setting::Bool("right-clicker-wool-only","Wool only",false, "Only right click when holding a wool block"),
  Setting::Bool("right-clicker-projectiles","Projectiles",false, "Only right click when holding a projectile"),
  Setting::Bool("right-clicker-inventory","Inventory",false, "Right click while inside your inventory - requires you to hold SHIFT"),
  Setting::Bool("right-clicker-ignore-left-click","Ignore left click",false, "Only right click when not pressing left click"),
  Setting::Float("right-clicker-start-delay","Start delay",0.0f, 0.0f, 1000.0f, 1.0f, 0, "Delay (in milliseconds) the clicker will wait before clicking for you")
  }));
  mm.add(Module("fast-break", "Fast Break", "", Category::Utility, Behavior::create("fast-break"), {
  Setting::Bool("fast-break-tools-only","Tools only",false, "Only apply fast break while using tools"),
  Setting::Bool("fast-break-instant","Instant",false, "Instantly break blocks"),
  Setting::Bool("fast-break-ignore-beds","Ignore beds",false, "Don't increase the speed for breaking beds"),
  Setting::Float("fast-break-multiplier","Multiplier",1.0f, 1.0f, 2.0f, 0.01f, 2, "Multiplier to apply to the block breaking speed, recommend low values for less detectability")
  }));
  mm.add(Module("refill", "Refill", "", Category::Utility, Behavior::create("refill"), {
  Setting::Key("refill-refill-key","Refill key",0, "Bind to trigger refill"),
  Setting::Enum("refill-items","Items",{"Potions","Soups","Both"}, 0, "Items to refill"),
  Setting::Float("refill-speed","Speed",0.0f, 0.0f, 10.0f, 1.0f, 0, "Speed of the refill"),
  Setting::Bool("refill-real-inputs","Real inputs",false, "Use real mouse and keyboard inputs to refill"),
  Setting::Bool("refill-clear-hotbar","Clear hotbar",false, "Move empty bowls into your inventory when refilling"),
  Setting::Bool("refill-auto-refill","Auto refill",false, "Automatically refill soups or potions when your hotbar gets low")
  }));
  mm.add(Module("auto-totem", "Auto Totem", "", Category::Utility, Behavior::create("auto-totem"), {
  Setting::Bool("auto-totem-switch-back","Switch back",false, "Automatically switch back to your original item once health is recovered"),
  Setting::Float("auto-totem-delay","Delay",78.0f, 0.0f, 500.0f, 1.0f, 0, "Delay (ms) between opening your inventory and equipping a totem")
  }));
  mm.add(Module("friends", "Friends", "", Category::Options, Behavior::create("friends"), {
  Setting::Bool("friends-middle-click-friends","Middle click friends",false, "Middle-clicking players will add them as friends"),
  Setting::Bool("friends-friend-color","Friend color",true, "Primary color used to identify friends"),
  Setting::Bool("friends-ignore-friends-for-visuals","Ignore friends for visuals",false, "Ignore friends for visual modules")
  }));
  mm.add(Module("options", "Options", "", Category::Options, Behavior::create("options"), {
  Setting::Bool("options-no-hit-delay","No hit delay",true, "Remove the 1.8 click delay when swinging"),
  Setting::Bool("options-no-jump-delay","No jump delay",false, "Remove the cooldown when holding the jump key"),
  Setting::Bool("options-no-use-delay","No use delay",false, "Remove the delay when you finish eating food or drinking potions"),
  Setting::Bool("options-fullbright","Fullbright",false, "Increase brightness to see in dark places"),
  Setting::Bool("options-axes-are-weapons","Axes are weapons",false, "Count axes as weapons"),
  Setting::Enum("options-graphics","Graphics",{"Fancy","Fast"}, 0, "Global client graphics setting, fast should result in higher FPS but less visual fidelity"),
  Setting::Float("options-gui-hue","GUI Theme",292.0f, 0.0f, 360.0f, 1.0f, 0, "Color of the menu and the HUD text"),
  Setting::Enum("options-menu-background","Background",{"Black","Blur","See Through"}, 0, "Behind the menu in Internal mode: solid black, the game blurred, or the game as it is"),
  Setting::Float("options-menu-blur","Blur Strength",6.0f, 1.0f, 20.0f, 1.0f, 0, "How strongly the game is blurred behind the menu")
  }));
  mm.add(Module("teams", "Teams", "", Category::Options, Behavior::create("teams"), {
  Setting::Enum("teams-team-mode","Team mode",{"Disabled","Color","Server"}, 0, "How to detect teammates, color is recommended on most servers"),
  Setting::Bool("teams-team-color","Team color",false, "Primary color used to identify teams"),
  Setting::Bool("teams-ignore-teams-for-visuals","Ignore teams for visuals",false, "Ignore teammates for visual modules")
  }));
}
} // namespace grinch
