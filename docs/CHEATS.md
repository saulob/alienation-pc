# Cheats (0.2.0, in development)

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

The three actions are one-shot commands of the in-game menus (F10 and F1). They are not settings: nothing stays On,
nothing is saved to the launcher, each press is carried out once, and a press the game has not used yet is dropped
when the menu closes.

## Local co-op

- The six toggled rows apply to **every local human player** (`player_idx` 0 to 3, `is_local_player` true), each
  evaluated on its own. Remote players, AI-driven players, enemies and any player the port cannot identify are never
  changed.
- **Level Up** and **Add XP Multiplier** reach **every local human once** per press: the press makes a round over the
  local slots that ran recently, and each slot takes its turn on its own, in any order. A player at the level cap is
  handled without a level; a player who stops running is dropped; a slot whose multiplier cannot be raised stays
  pending until the menu closes. Each player keeps their own multiplier.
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
    makes that step 20 times larger, at most a quarter of a charge per frame. The game's own charge count, HUD bar and
    recharge sound follow. Grenades are still used up normally.
  - *Class abilities*: the HUD bar is the ability's `charge_phase`, which the game fills only from ability pickups.
    While an ability is "charging", the cheat fills it by 1/30 at each of the game's ready checks, about half a second
    in total. The game's own check then makes it ready. The active time of an ability is unchanged.
- **Movement Speed**: the player's locomotion states scale their walking velocity by the game's own speed multiplier
  (armor speed, boosts and slows). The cheat multiplies that value, so only horizontal locomotion changes.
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
- **Add 10 Ability Points**: the game does not store unused points. It computes them for each tree (active and
  passive) from the level schedule, talent-point items and spent upgrades, in the player and in the talent menu.
  - A press adds 5 to each tree's count wherever the game computes it, and to the HUD's cached value at once.
  - Spending them works like spending earned points, and what is spent is saved as usual.
  - Points not spent before the game is closed are not kept.
- **Level Up (+1 Level)**:
  - A press makes the player's next XP tick run the game's award pass.
  - At the game's own level-up check, the armor XP is raised to the next threshold from the game's
    `player_level_xp` table once. The game then levels up through its own path: level, trophies, ability point
    schedule and HUD.
  - Mission XP is not inflated.
  - At the level cap, the press does nothing.

## How they are set

- **Launcher, Cheats page**: the saved defaults in `user/alienation.ini`:
  - `cheat_infinite_health`, `cheat_infinite_ammo`, `cheat_infinite_rush`
  - `cheat_fast_cooldowns`, `cheat_movement_speed`, `cheat_damage_multiplier`

  A missing or invalid value is Off; a Movement Speed of 6 or 10 from an older version is Off. Lines of removed
  cheats, such as `cheat_experience_multiplier`, are left in the file and ignored. The actions are not on the launcher
  page.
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
| The menu rows shared by F10 and the Options page | `src/aln_cheat_menu.h` |
| The runtime state the menus and hooks read | `src/runtime_cheats.h`, `src/runtime_cheats.cpp` |
| Saved values, Online clearing, launcher page | `launcher/settings.cpp`, `launcher/launcher.cpp` |
| F10 menu and Options page | `gpu/shim/aln_overlay.cpp`, `gpu/shim/aln_options_menu.cpp` |
| Bytecode verification, traps and the trap handler | `src/script_hook.h`, `src/script_hook.cpp` |
| The interpreter table stub | `src/guest_hook.c` (`guest_hook_install_table_entry`) |
| Tests (`tools\test.ps1`, section Cheats) | `tests/cheats_tests.cpp`, `tests/script_hook_tests.cpp`; the real files in `tests/patch_site_tests.py` |
