# Cheats

Optional gameplay modifiers for offline and local play. Every cheat is **Off** by default.

| Row | Choices | Applies to |
| --- | --- | --- |
| Infinite Health | Off / On | local players' health |
| Infinite Ammo | Off / On | local players' guns: the magazine never empties, so they never reload |
| Infinite Rush | Off / On | the Rush cooldown only |
| Fast Cooldowns | Off / On | local players' grenade / equipment recharge and class ability charge |
| Add 10 Ability Points | action (Add) | one press adds 10 ability points |
| Level Up (+1 Level) | action (Add) | one press is one level-up |
| Add XP Multiplier (+1x) | action (Add) | one press raises the game's own XP multiplier (the number next to LEVEL) by 1x |
| Movement Speed | Off / 2x / 4x | local players' walking and running speed |
| Damage Multiplier | Off / 2x / 4x / 6x / 10x / 100x | HP enemies lose to local players' hits |
| No Clip | Off / On | Player 1 walks through walls and obstacles without falling; LB + RB or Home returns it to ground level; session only, never saved |
| Stealth Mode | Off / On | local players are left out of enemy sight and targeting |

The three actions are one-shot commands of the in-game menus (F10 and F1). They are not settings: nothing stays On,
nothing is saved to the launcher, each press is carried out once, and a press the game has not used yet is dropped
when the menu closes.

## Local co-op

- The toggled rows except No Clip apply to **every local human player** (`player_idx` 0 to 3, `is_local_player` true), each
  evaluated on its own. Remote players, AI-driven players, enemies and any player the port cannot identify are never
  changed.
- **Level Up** and **Add XP Multiplier** reach **every local human once** per press: the press makes a round over the
  local slots that ran recently, and each slot takes its turn on its own, in any order. A player at the level cap is
  handled without a level; a player who stops running is dropped; a slot whose multiplier cannot be raised stays
  pending until the menu closes. Each player keeps their own multiplier.
- **No Clip** is **Player 1 only** (slot 0): the co-op camera and its leash follow every player, so a guest's free
  movement is not reliable. Guests keep normal movement and collision.
- **Add 10 Ability Points** is **Player 1 only** (slot 0): the shared menu does not know which player opened it. It
  waits if Player 1 is not a local human, and also adds the bonus to the talent menu's count, which does not say whose
  menu it is.

## Status

All rows have script sites on CUSA00062 1.00, CUSA00062 1.06 and CUSA04430 1.00. The sites are checked against each
build's own files when the game starts.

| Row | In game |
| --- | --- |
| Infinite Health, Infinite Ammo, Infinite Rush, Fast Cooldowns, Add 10 Ability Points, Level Up, Movement Speed, Damage Multiplier | confirmed |
| Add XP Multiplier (+1x) | not confirmed yet |
| No Clip | wall crossing and the return on Off confirmed on Windows, CUSA00062 1.06; the manual ground reset is headless-verified on all three builds and the pad/keyboard path is the same on every platform; not yet played on 1.00, ASIA/KR or Linux |
| Stealth Mode | CUSA00062 1.06 confirmed in game on Windows; 1.00, ASIA/KR and Linux not yet |

The launcher lists Movement Speed before Damage Multiplier; the F10 and Options menus list Damage Multiplier first.

## How it works

Alienation keeps these values in its **Stated** script machines (the one bytecode block in `stream.dat`):

- **Traps.** When the game reads that block, the port's script overlay (the one that adds Exit Game) checks every
  site first: the header, the constant names, a decode of the whole code, and each site's bytes, which must be exact
  and unique. Only then is the site's opcode replaced by `0x44`, which the game's compiler never emits. Nothing is
  written to `stream.dat` on disk.
- **Handler.** The interpreter's jump table entry for `0x44` runs the cheat, then the original instruction, once.
  A `0x44` that is not one of the port's sites goes to the game's own handler.
- **Identity.** A site changes a value only for a local human's `AN.Player.Player_Character` machine
  (`is_local_player` true and `player_idx` 0 to 3), for a weapon whose `owner` chain leads to such a player, or for
  damage whose source resolves to one. Names are compared the way the
  interpreter does: heap strings, by name hash and then by text. Enemies and other machines that share the code are
  never changed.

What each row does:

- **Infinite Health**: in the player's damage handlers, a write that would lower `_health.hitpoints` keeps the current
  value. Heals still work.
- **Infinite Ammo**: each player gun keeps its magazine in `_charges.current_ammo`. The guns are
  `AN.Weapons.Super_Gun` (data-driven, one machine per gun) plus the Flamethrower, 360 Beam and Targeting Missile
  Launcher.
  - A shot that would lower that count keeps it, so the gun never has to reload.
  - Switching weapons is unchanged.
  - It applies only when the weapon's owner resolves to a player, following references the way the game's own resolver
    does, and only when that resolver verifies.
- **Infinite Rush**: a write that would raise the player's `rush_cooldown_timer` keeps the current value.
- **Fast Cooldowns**:
  - *Grenades and equipment*: a used slot refills each frame by `delta_t * ammo_replenish_rate / 100`. The cheat
    makes that step 20 times larger, at most 15 charges per second of game time and never half a charge in one frame,
    so 30 and 60 FPS gameplay refill alike. The game's own charge count, HUD bar and recharge sound follow. Grenades
    are still used up normally.
  - *Class abilities*: the HUD bar is the ability's `charge_phase`, which the game fills only from ability pickups.
    While an ability is "charging", the cheat fills it at each of the game's ready checks (one per game step) over half
    a second of game time: 1/15 per check at 30 FPS gameplay, 1/30 at 60. The game's own check then makes it ready.
    The active time of an ability is unchanged.
- **Movement Speed**: the player's locomotion states scale their walking velocity by the game's own speed multiplier
  (armor speed, boosts and slows). The cheat multiplies that value, which becomes both the animation's speed (`beh_vel`)
  and the target velocity the locomotion gives the rigid body, so only horizontal locomotion changes. With No Clip On
  the character is placed by free movement instead, and No Clip multiplies its own step by the same value.
- **Add XP Multiplier (+1x)**: the game has its own XP multiplier, the number shown next to LEVEL and MISSION XP. It is
  the float `_money.pocket_multiplier` of the player: the HUD shows its integer part, and the XP award is scaled by the
  same integer. The game grows it continuously as you earn XP, clamps it at `_money.pocket_multiplier_max` (5 by
  default), and resets it to 1 when the player dies.
  - A press sets it to the next whole number, so 3x becomes 4x. Where the game would clamp the value back at its cap,
    the cap is raised to the new value.
  - Nothing is multiplied by the port. The HUD number, the XP bank and the level progression all follow the game's own
    field, so the HUD shows the change by itself.
  - The value keeps the game's own lifetime: it is player data of the running game, it grows and resets the way the
    game does, and the port does not store it or reset it.
  - A press is carried out at the player's next XP tick. Online Play blocks it. At a displayed 10x the game's own
    multiplier trophy logic applies as usual.
- **Damage Multiplier**: every damage source sends a `damage` message whose `from` is its root owner. Each enemy's
  health component sums a frame's messages into one damage value and then writes
  `hitpoints = max(min_hitpoints, hitpoints - damage)`.
  - At that write, the cheat checks that the machine is an enemy (tag `alien`) writing its own health, and that the
    value on the stack is the game's own result.
  - It also checks that the frame's largest hit resolves, through its owner chain, to the local player.
  - Only then is the HP loss multiplied: `max(min_hitpoints, hitpoints - N * damage)`. The game's damage value is
    kept for hit reactions, blood, statistics and stagger.
  - The game reads the new HP afterwards for death and gibbing, so a multiplied lethal hit kills in that one hit.
  - Guns, shotguns, revolvers, heavy weapons, grenades and explosions, class abilities and melee/Rush all use this
    path.
  - Not multiplied: the melee damage-over-time perk, hives, turrets and destructible objects with their own health
    variable, and enemy front shields.
- **Stealth Mode**: the player's stealth update writes `_stealth.invisible`, and enemy sight filters read that field to
  drop a target. The cheat makes that write true for local humans, so the enemy candidate lists leave them out
  without touching the players' own state. Remote and AI-driven players are never changed, and a spawner's scripted
  `aggro_to_player` is left as the mission sets it.
- **Add 10 Ability Points**: the game does not store unused points. It computes them for each tree (active and
  passive) from the level schedule, talent-point items and spent upgrades, in the player and in the talent menu.
  - A press adds 5 to each tree's count wherever the game computes it, and to the HUD's cached value at once.
  - Spending them works like spending earned points, and what is spent is saved as usual.
  - Points not spent before the game is closed are not kept: the game stores no unused points. After a restart it
    counts them again from the level schedule and talent-point items minus the upgrades bought, and every way out of
    that count is `max(0, total)` (checked in all three builds). Upgrades bought with the bonus stay bought, so the tree
    shows 0 unused points until levels earned later have repaid them; nothing goes negative and the save format is
    unchanged. Keeping the bonus would need a value the game saves, and the only one it counts (talent-point items)
    exists in the inventory only after such an item was picked up.
- **Level Up (+1 Level)**:
  - A press makes the player's next XP tick run the game's award pass.
  - At the game's own level-up check, the armor XP is raised to the next threshold from the game's
    `player_level_xp` table once. The game then levels up through its own path: level, trophies, ability point
    schedule and HUD.
  - Mission XP is not inflated.
  - At the level cap, the press does nothing.

## No Clip

No Clip switches on the developers' own free-movement mode of the player machine (`wallhack`), which every build still
has, dormant in release because its toggle only comes from the debug events. Only Player 1. The usual movement (left
stick, or the movement keys) then moves a marker, and each frame the game casts its own ray from 100 units above to 100
below the marker against the ground layers (layer 20) and puts the character, its animation, its scene and its rigid
body at the first surface the ray hit.

Left alone, that mode is a developer's fly-over tool (alienation_233): the marker moves at 10 units a second per unit of
stick times a ramp that keeps growing while the stick is held, and the first surface from above is the top of whatever
stands there, so the character lands on trains, crate stacks and walls. No Clip changes both at the game's own values:

- **Speed:** at the marker store, the game's step is divided by its ramp and scaled from the base of 10 to the
  character's own walking speed, so direction, stick strength and the game's frame time stay the game's. The player's
  speed comes from its animations, not from a script value, so the port measures it from the character's normal
  walking before No Clip is turned on (the fastest steady stretch, per unit of stick, only with Movement Speed Off).
  Until the character has walked, the speed is the game's base without the ramp. Movement Speed multiplies that speed
  (2x, 4x), from the next frame on when it changes; the log names the base, the multiplier and the result.
- **Height:** at the ray's answer, the hit point's height becomes the character's own before the game places it there.
  Ground within 0.4 units of that height is followed a little per step (stairs and slopes); anything higher (a train's
  roof, a crate stack, a wall's top) or lower (a pit) keeps the height, so the character goes through obstacles and
  over gaps instead of onto or into them. When the ray finds nothing at all (a hole into the void, past the edge of the
  level), the game takes its own "no ground" path, which places nothing, and the marker goes back to the last spot.
- **Manual ground reset:** LB + RB together on Player 1's controller, or Home on the keyboard, asks the next free
  frame to probe the ground under the character's own horizontal position and place it there whatever the height (a
  crate stack above it or a drop below it), keeping its horizontal position and orientation. The marker and held height
  move with it, so free movement goes on. With no ground under it, nothing is placed and the character stays where it
  is. A press asks once; another needs every reset input released first. Home is left to Visual Diagnostics when that
  shortcut is Home.
- **The game's own drop:** in 1.06 and KR, right after each placement free movement asks for a `fall_through` message
  (the pit triggers send it) and on true teleports the body 10 units down. While No Clip moves Player 1 that drop is
  skipped, so a pit crossed at the kept height does not pull the character under it (alienation_234). EU 1.00 has no
  such branch. With No Clip Off the game's normal fall-through is untouched.

The character's rigid body is never changed: it stays the dynamic body the game made, so floors, ramps and stairs keep
holding it exactly as in normal play.

The game's script loader walks the code once when it loads it and rewrites native calls of intrinsics in place. A trap
byte over a longer instruction moved that walk: in every build it read the `wallhack` hash of the free-movement test as
a native call and rewrote it (alienation_229: `09 47 47`), so that test failed and free movement never ran (alienation_220
to alienation_229). Traps the loader would read differently are now written into the live code after it has run, on the
first trap the game executes; the loader meets exactly the original calls. alienation_233 confirmed that free movement
runs and the character follows the marker. Crossing at a kept height and the return when No Clip is turned Off are
confirmed in game on Windows with CUSA00062 1.06; the other builds and Linux have not been played with it yet.

The previous version made the rigid body keyframed to get through walls. A keyframed body gets no contact from static
geometry, floors included, so the character sank under the ground while free movement still carried it sideways, and
turned dynamic again it kept the speed it had gathered and fell through the map (alienation_223). Nothing of that is
left.

What it looks like:

- **On:** walls and obstacles do not stop the character; it walks through them at its normal speed and height, visible,
  with the camera following. There is no up or down. Stairs and slopes are followed; trains, crate stacks and walls are
  crossed at the same height, never climbed; small gaps are crossed without falling. A hole into the void and the edge
  of the level hold the character on the last ground. Its state shows only in its F10 and Options row.
- **Off:** where the character has ground at its own height, normal movement and collision go on from there. Inside an
  obstacle or over a gap, free movement first carries it back to the last spot where its body stood on such ground,
  and lets go there. That spot (or, before any, the one where No Clip was turned on) is the safe position; a placement
  the body was not found at a frame later never becomes one. Until the character has walked a step from where No Clip
  went off, the port watches it: stuck (moving the stick without moving for 0.75 s), thrown out of geometry, or 3 units
  below where it was, puts it back at the safe position through the game's own placement, and when the body cannot be
  placed there, at the spot No Clip was turned on at. That counts only once the character stands at that spot's
  height, and the spot is watched again before No Clip lets go. Standing still is not stuck. After two failed restores,
  or if the game cannot place the character anywhere, free movement stays on there, the cheat shows On again and the
  log says so.
- **Under its height while On:** the body is read a physics step after each placement. With nothing under it (inside an
  obstacle, over a gap) it ends that step a steady distance lower (alienation_235: 0.50 rising to 0.58, never more),
  and the next placement puts it back: the crossing goes on. A push from the physics or a long frame (a save, a hitch)
  is undone the same way. Only a body that keeps getting further under (0.5 units more than its least offset since it
  went under, checked every 0.5 s) is falling; then the character goes back to the last spot that held it, whose ground
  stops the fall.
- **Dead or under scripted control** (vehicle, climbing, vaulting, grabbed, ragdoll, drop pod respawn, teleport): No
  Clip is suspended without moving the character and comes back where the game puts the player.
- **Level change, quit:** the next player machine starts without the mode; No Clip turns it on again there while the
  cheat is On. No Clip changes no save code or format; reaching a checkpoint or objective through a wall counts as the
  game normally counts it.
- **Log lines**, only on changes: `No Clip enabled` / `disabled` / `rejected` (dead, scripted or no position yet);
  `No Clip speed` (on enabling and when Movement Speed changes: the speed per unit of stick, the base and whether it
  was measured, the multiplier); `No Clip movement active` once the character follows the marker, `No Clip movement
  blocked` when it stays behind it for 2 s; `No Clip crossing` (first obstacle or gap of each On); `No Clip movement
  held` (first time the ray found nothing); `No Clip: the game's fall-through drop was skipped` (first of each On);
  `No Clip body offset steady` (once per On) and `No Clip falling` (back to the last safe ground), each with the held
  height, the body's, its offsets at the start and now and whether there was ground at that height; `No Clip
  height not held`; `No Clip ground reset` (placed under the character) and `No Clip ground reset failed` (no ground
  there); `No Clip off: returning to the last spot with ground` first; `No Clip safe position restored`,
  `No Clip off: normal movement confirmed`, `No Clip safe-position recovery failed`.
- **Snapshot**, once per On, right after `movement blocked`: one `No Clip snapshot` line. It counts, since No Clip went
  on, what the game's free-movement handler did at its checkpoints, for Player 1's machine and for any machine: the
  frames with `wallhack` set, each of the five instructions from right after the toggle branch to the block's own
  `wallhack == true` test (`reserve`, `getv wallhack`, `true`, `eq`, the test) with the VM stack depth at the first
  arrival and the first one never reached, the test true and false separately, marker stores and whether they moved
  the marker, probes, hits and accepted placements; the checkpoints of one frame in order; the live bytes of those
  instructions against the patched script. Then the stick, the marker, the last probe, the placement request on the
  rigid body (read only), the character and the scene, and where the character stops. Checkpoints only watch: the
  game's instruction runs unchanged. A checkpoint that counted nothing is reported as not observed
  (`ENTRY_NOT_OBSERVED`), never as a false condition; `CONDITION_FALSE` needs the test to have run and been false.

## How they are set

- **Launcher, Cheats page**: the saved defaults in `user/alienation.ini`:
  - `cheat_infinite_health`, `cheat_infinite_ammo`, `cheat_infinite_rush`
  - `cheat_fast_cooldowns`, `cheat_movement_speed`, `cheat_damage_multiplier`, `cheat_stealth`

  A missing or invalid value is Off; a Movement Speed of 6 or 10 from an older version is Off. Lines of removed
  cheats, such as `cheat_experience_multiplier`, are left in the file and ignored. The actions are not on the
  launcher page.
- **Launcher, Cheats page, No Clip** (session-only row): a choice for the game started from this launcher only. Play gives it
  to the game (in the launcher's process, or as `--aln-session-cheat=` to the separate game process with Allow overlay
  programs on). It is never read from or written to `alienation.ini`, never given under Online Play, and is Off again
  at the next start of the program or of the game on its own.
- **F10 in game**: the Cheats menu.
  - Up/Down (D-pad or left stick) selects a row.
  - Enter or A changes the selected row or runs its action.
  - F10, Escape or B closes the menu.
  - Changes apply **only to the running session**.
- **F1 Options menu, Cheats page**: the same rows and the same session-only changes.
- The F10 key is the **Cheats menu** port hotkey on the launcher's **Controls** page (`hotkey_cheats_menu`).

The Cheats menu and the Options menu are never open together. While a menu is open the game gets no input. After it
closes, the game gets its input back only once the keys and buttons pressed in the menu are released.

## Online Play lockout

Cheats are for offline and local play. Online Play is the launcher's **Online play** switch (`online_enabled`) or the
`ALN_ONLINE` environment variable, which overrides it. While it is on:

- every cheat is Off and no action can be requested, and pending presses and the ability point bonus are dropped; the
  script traps are not installed, and a trap reached anyway changes nothing;
- the launcher writes every saved cheat back to Off, and its Cheats page shows only
  "Cheats are disabled while Online Play is enabled";
- F10 does not open the Cheats menu; it shows that line as a notice instead;
- the F1 Options menu has no Cheats page.

## Code

| Part | File |
| --- | --- |
| The cheat and action lists, choices, session layer, action requests and Online gate | `src/aln_cheats.h` |
| No Clip's decisions: enabling, speed and height, leaving, safe position, recovery and the manual ground reset | `src/aln_noclip.h` |
| No Clip's LB + RB / Home reset input, one request per press | `src/aln_noclip_input.h`, `src/runtime_pad.c`, `gpu/shim/alngpu.cpp` |
| The launcher's Cheats page rows and No Clip's session choice | `launcher/cheats_page.cpp`, `launcher/settings.cpp` |
| The menu rows shared by F10 and the Options page | `src/aln_cheat_menu.h` |
| The runtime state the menus and hooks read | `src/runtime_cheats.h`, `src/runtime_cheats.cpp` |
| Saved values, Online clearing, launcher page | `launcher/settings.cpp`, `launcher/launcher.cpp` |
| F10 menu and Options page | `gpu/shim/aln_overlay.cpp`, `gpu/shim/aln_options_menu.cpp` |
| Bytecode verification, traps and the trap handler | `src/script_hook.h`, `src/script_hook.cpp` |
| The interpreter table stub | `src/guest_hook.c` (`guest_hook_install_table_entry`) |
| Tests (`tools\test.ps1`, section Cheats; `-Filter ALN-NOCLIP` for No Clip) | `tests/cheats_tests.cpp`, `tests/script_hook_tests.cpp` (`--noclip`), `tests/launcher_ui_tests.cpp`, `tests/local_pad_tests.c`, `tests/options_shortcut_tests.cpp`, `tests/cheat_parity_tests.py`; the real files in `tests/patch_site_tests.py` |
