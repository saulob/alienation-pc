# Alienation PC v0.2.0

v0.2.0 adds European DLC support, a complete set of offline cheats with No Clip, the original 30 FPS gameplay speed as
the default, and a long list of stability fixes and crash diagnostics for Windows, Linux and the Steam Deck.

**No game files are included.** You need your own legally obtained Alienation PS4 package (`.pkg`) of a supported build,
and your own DLC packages for DLC. The launcher installs them; nothing of the original game is distributed.

The built-in updater installs v0.2.0 over v0.1.1 without touching the installed game, the official update, installed
DLC, saves, settings or logs.

**After updating, check Frame rate** (launcher, Gameplay page): v0.2.0 restores the game's original 30 FPS gameplay,
and settings from v0.1.1 start at 30 FPS gameplay. If you played at 60 FPS or above, choose **60 FPS (Enhanced)** or
your previous rate again.

## Highlights

- **DLC**: install the 18 European add-ons for CUSA00062 1.06 (official update or complete package) from your own
  packages, one by one or a whole folder at once, from the new DLC page of the launcher, on Windows, Linux and the
  Steam Deck ([Issue #7](https://github.com/saulob/alienation-pc/issues/7)). 1.00 and ASIA/KR have no DLC in the game
  itself
- **Cheats**: a launcher Cheats page, an F10 Cheats menu and a Cheats page in the F1 Options menu, with ten cheats
  including **No Clip** and **Movement Speed**, all Off by default and locked during Online Play
  ([Issue #3](https://github.com/saulob/alienation-pc/issues/3))
- **Original game speed**: 30 FPS gameplay is the default again, as on the PlayStation 4, with 60 FPS as an option. This
  fixes the slow motion seen on computers that could not hold 60 FPS during gameplay (ALN-AWMHBY)
- **Configurable Options menu shortcut** for controllers, so L3 + R3 no longer opens the menu by accident in combat
  ([Issue #1](https://github.com/saulob/alienation-pc/issues/1))
- **Stability**: a GPU crash on Pripyat fixed (ALN-X3L4LH), out-of-bounds 3D image copies fixed, texture cache churn and
  a warm shader cache defect fixed ([Issue #14](https://github.com/saulob/alienation-pc/issues/14)), half-rate
  presentation at 30 FPS fixed ([Issue #5](https://github.com/saulob/alienation-pc/issues/5))
- **Diagnostics** for every open Bug Report class: device losses, GPU and flip stalls, freezes, save stalls and render
  artifacts now leave much more precise evidence in the log
- **RecompLauncher** support ([Issue #15](https://github.com/saulob/alienation-pc/issues/15))

## DLC support

Open the **DLC** page (below **Play** in the launcher) and choose **Install DLC...** for one `.pkg`, or **Install all
from folder...** to install every recognized package of a folder. Each package is checked (title, region, publisher,
content ID and the catalog of known add-ons) and extracted into a temporary folder before it is put in place, so a
package that fails or is cancelled never leaves a half-installed add-on. Source packages are only read.

- **DLC by build:**

  | Build | Region | Installation | DLC | Why |
  | --- | --- | --- | --- | --- |
  | CUSA00062 1.06 | EUR | base + official 1.06 update | 18 add-ons | the executable asks for exactly these 18 labels and its scripts hold their content |
  | CUSA00062 1.06 | EUR | complete 1.06 package | 18 add-ons | the same executable and scripts |
  | CUSA00062 1.00 | EUR | base package | none (installed DLC kept as **Inactive**) | no add-on query and no add-on content: both came with the 1.06 update |
  | CUSA04430 1.00 | ASIA/KR | base package | none (European DLC refused) | no add-on query and no add-on content; Asian DLC would need a CUSA04430 update no supported build has |

  Windows, Linux and the Steam Deck use the same installer, catalog and runtime, so the same 18 add-ons are offered
  on each platform for the same builds.
- **Activation:** there is no switch. An installed add-on is active whenever a 1.06 game starts; to deactivate it,
  remove it on the DLC page. Close the game before installing or removing DLC.
- **Storage:** `game\addcont\CUSA00062\<label>`, beside the game and outside the AppImage on Linux. Updating the port,
  removing the official update or switching builds keeps installed DLC.
- **How it works:** the 1.06 game asks for each add-on by its entitlement label and unlocks content its own scripts
  and data already hold; it never reads files from a DLC package. The port answers "installed" for each installed
  add-on, and the game is told about exactly the add-ons the launcher lists as **Installed**.
- **Commando Voice (`ANCOMMSMSGPACK01`):** the game's own label table holds this add-on and its scripts unlock commando
  voice messages with it, so it is now in the catalog. No package of it was available for testing; only a genuine
  package with exactly the content ID `EP9000-CUSA00062_00-ANCOMMSMSGPACK01` installs.
- **Bundles:** Conquerors Pack, Survivors Pack and the DLC Season Pass are store entitlements of their own whose
  contents come as separate add-on packages, and the game never asks for a bundle's label. A bundle package is
  refused with a message to install the add-ons it contains, and a folder batch counts it as **Bundles skipped**.
- **Unknown packages** are refused without any change, and the log gets a short diagnostics block (no personal paths)
  so support can be added later.

**What was validated:**

| Level | Status |
| --- | --- |
| Installation validated | automatically, with synthetic packages: identity, region and catalog checks; truncated, damaged and mismatched packages, bundles and unknown labels refused without a change; reinstallation, removal (also with a file held open), cancellation, unsafe folders and links on Windows and Linux paths; DLC kept while the official update is installed and removed |
| Entitlement validated | automatically: the per-label answer on official 1.06 and the complete 1.06 package, none on 1.00 and ASIA/KR |
| Content recognized by the game | statically, on the real files of each build: 1.06 asks for exactly the catalog's 18 add-ons and its scripts check them; 1.00 and ASIA/KR have neither |
| Gameplay confirmed | **not yet**, on any build or platform; no real DLC package was installed in the automated tests |

Bug Reports about DLC are welcome.

The DLC support builds on the local DLC installer and AppContent work proposed by @jusseppe88 in
[PR #6](https://github.com/saulob/alienation-pc/pull/6).

## Cheats

Cheats are for offline and local play. Every cheat is **Off** by default.

| Cheat | Choices | Applies to |
| --- | --- | --- |
| Infinite Health | Off / On | every local player |
| Infinite Ammo | Off / On | every local player's guns: the magazine never empties |
| Infinite Rush | Off / On | every local player's Rush cooldown |
| Fast Cooldowns | Off / On | grenade and equipment recharge and class ability charge |
| Add 10 Ability Points | action | Player 1 |
| Level Up (+1 Level) | action | every local player, once per press |
| Add XP Multiplier (+1x) | action | the game's own XP multiplier, every local player, once per press |
| Damage Multiplier | Off / 2x / 4x / 6x / 10x / 100x | damage your hits deal to enemies |
| Movement Speed | Off / 2x / 4x | every local player's walking and running speed |
| No Clip | Off / On | Player 1 walks through walls and obstacles at a constant height |

- **Where:** the launcher's **Cheats** page saves the toggles; the **F10** Cheats menu and the **Cheats** page of the
  **F1** Options menu change them for the running session only. F10 is a configurable hotkey on the launcher's
  Controls page. The three actions exist only in the in-game menus and are never saved.
- **No Clip** is chosen per session and never saved. It keeps the character at its height, follows stairs and slopes,
  crosses obstacles and gaps, stops at the edge of the level, and on Off returns the character to the last safe ground
  before normal movement resumes. Movement Speed also scales No Clip.
- **Movement Speed** changes the real movement, not only the animation.
- **Fast Cooldowns** now refills grenades and equipment and charges class abilities at the same speed at 30 and 60 FPS
  gameplay (abilities in half a second of game time); before, both were twice as fast at 60 as at 30.
- **Online Play** (the launcher switch or `ALN_ONLINE`) turns every cheat Off for the whole session: the game's scripts
  are not hooked at all, F10 only shows a notice, and the Options menu has no Cheats page.
- Saves keep their normal format; cheats are applied to the running game only.

**What was validated:** every cheat site is checked byte for byte on the three builds, and the cheat handlers, the
Online Play lockout, local co-op and No Clip's movement were tested automatically. In game, all cheats except Add XP
Multiplier (+1x) were confirmed; No Clip's wall crossing and return were confirmed only on Windows with CUSA00062 1.06.

## Fixes and improvements

- **Original 30 FPS gameplay** (ALN-AWMHBY): the game's own scripts run gameplay at 29.97 FPS and menus at 59.94 FPS, and
  never catch up a late frame. v0.1.1 always ran gameplay at 60, so a computer that could not hold 60 played in slow
  motion. **Frame rate** is now one setting: **30 FPS (Original, Recommended)** by default, **60 FPS (Enhanced)**, and
  90 to 240 FPS or Unlimited (60 FPS gameplay with the latest frame repeated)
- **Half-rate presentation at 30 FPS** ([Issue #5](https://github.com/saulob/alienation-pc/issues/5)): a frame filter
  could show only every second frame of a game already running at 30 FPS or less. Fixed
- **GPU crash on Pripyat** (ALN-X3L4LH): a texture was redirected to a depth image too small for it, which ended in a
  GPU assertion. A redirect now happens only when the image holds every level and layer the texture uses
- **3D image copies** (ALN-SWYMQ3): copies between 3D images could go past the end of the smaller image. Every copy now
  stays inside both images. This was not the cause of the report's device loss, which remains unexplained
- **Texture cache and warm shader cache** ([Issue #14](https://github.com/saulob/alienation-pc/issues/14)): the cache
  no longer evicts and re-creates its working set in a loop on 4 to 6 GB cards, and two defects of shader caches
  restored from a previous run were fixed (one could give a draw another shader variant's data)
- **Presentation** (ALN-BCTMSR, ALN-8EWF87): the window is no longer cleared when the picture covers it, and repeated
  frames stay inside their display refresh interval
- **Runtime:** a race between detaching and joining a thread fixed; pipeline cache warm start is faster
- **Launcher updater:** the cleanup of old update folders is stopped and finished with the launcher instead of running
  on unattended, and an error in it can no longer end the launcher
- **Logs under memory pressure:** "over budget" and "in system memory" warnings for images and buffers are logged the
  first 16 times and then every 512th time with a running count, so a long stretch on a 4 to 6 GB card no longer
  pushes the rest of the session log out of a Bug Report; the GPU trace still records every fallback
- **Flip stall reports:** a GPU wait starting on one thread while another ended could be reported without its start
  time; fixed
- **Diagnostics only**, for reports whose cause is not proven yet: device losses on NVIDIA, AMD and Intel Arc
  (ALN-S396F4, ALN-PJ28VW, ALN-JBAVZY, ALN-SWYMQ3), flip-wait timeouts (ALN-8EWF87), freezes during explosions
  (ALN-EXMWMN), save stalls on the Steam Deck (ALN-VECBNJ) and render artifacts on Linux (ALN-7E2Z9T). The log now
  names the stuck thread or GPU wait, injected Vulkan layers, the GPU address of a fault and the texture cache state,
  and its lines are no longer interleaved
- **Crash reporting:** a crash before startup completes still leaves a report; Linux records faults from the earliest
  startup on; a device loss is named in the session end of a report

## Launcher and controllers

- **Options Menu Shortcut** ([Issue #1](https://github.com/saulob/alienation-pc/issues/1)): Controls page, Controller
  shortcuts: **L3 + R3 (Original)**, **View / Back + D-pad Up**, **L1 + D-pad Up**, **R1 + D-pad Up** or **Off**. With
  another choice, L3 and R3 together are normal game input again; F1 always opens the menu
- **Responsiveness:** graphics card detection and the cleanup of old update folders now run in the background, which
  addresses a stall of about two seconds after the first click (not yet confirmed on the affected systems); a launcher
  minimized at exit opens in the right place again, and Escape no longer clears the Bug Report text
- **Launcher drawing problems:** start with `--launcher --launcher-renderer software` to draw the launcher in software
  for that start
- **Bug Report:** the developer can ask you to test a fix (**Awaiting player test**, answered Yes or No in My reports),
  developer replies are announced, and an unsupported game build can be reported with an automatic description
- **Updater:** stalled, cut and redirected downloads and cancellation are handled more strictly, with stricter address
  checks; on Linux, `curl` ignores user `.curlrc` files
- **Controllers:** more than 16 unmapped joysticks no longer flood the log; the mouse cursor follows controller triggers
  with the game's own threshold
- **Store shortcut removed:** the 1.06 UPGRADES / STATUS screen no longer offers the PlayStation Store button, which has
  nothing to open on PC
- **RecompLauncher** ([Issue #15](https://github.com/saulob/alienation-pc/issues/15)): the AppImage carries
  `recomplauncher.json`, and the game uses RecompLauncher's data folder when started from it. The Windows ZIP will carry
  the manifest in a later release, because the updaters of v0.1.1 and older refuse a ZIP that contains it

## Online and local co-op

- **Online play** works as in v0.1.1: 2 to 4 players through the game's own squad menus, Windows and Linux together,
  with no PlayStation Network account. **Online Play turns every cheat Off** for the whole session, whatever was chosen
  in the launcher or in game.
- **Bug Report feedback:** the online service that receives Bug Reports has been updated for v0.2.0, so a report can
  now get developer replies and an **Awaiting player test** request with a Yes / No answer in **My reports**.
- **Local co-op** (CUSA00062 1.06, up to 4 players) is unchanged. The cheats reach every local player, except Add 10
  Ability Points and No Clip, which are for Player 1 only.

## Issues and community Bug Reports

### Issues

| Issue | Symptom | Fix | Status | Link |
| --- | --- | --- | --- | --- |
| #1 | L3 + R3 opens the Options menu by accident | Configurable Options Menu Shortcut, including Off | Fixed, awaiting reporter confirmation | [#1](https://github.com/saulob/alienation-pc/issues/1) |
| #3 | Cheats requested | Ten cheats with No Clip, Online Play lockout | Implemented, awaiting reporter confirmation | [#3](https://github.com/saulob/alienation-pc/issues/3) |
| #5 | Linux Intel slow motion at low frame rates | Half-rate presentation fixed; original 30 FPS gameplay | Improved, awaiting reporter confirmation | [#5](https://github.com/saulob/alienation-pc/issues/5) |
| #7 | Crashes in the second mission; DLC request | DLC support; general crash hardening, no direct crash fix proven | DLC added; crashes awaiting reporter confirmation | [#7](https://github.com/saulob/alienation-pc/issues/7) |
| #12 | PC players reported as too fast on leaderboards | Investigated: the port never submits scores to PlayStation Network leaderboards; the speed report is not reproduced | Not reproduced | [#12](https://github.com/saulob/alienation-pc/issues/12) |
| #13 | Slowdown that builds up on an RTX 3090 | GPU waits now attributed per site; the proposed patch was not adopted | Diagnostics only, unresolved | [#13](https://github.com/saulob/alienation-pc/issues/13) |
| #14 | Continuous slowdown; Steam Deck freeze with a warm shader cache | Texture cache churn and two warm shader cache defects fixed; 30 FPS default | Improved, awaiting reporter confirmation | [#14](https://github.com/saulob/alienation-pc/issues/14) |
| #15 | RecompLauncher support | Manifest, data folder and setup | Improved (Windows ZIP manifest in a later release) | [#15](https://github.com/saulob/alienation-pc/issues/15) |

Confirmed by their reporters since v0.1.1, with no further change in v0.2.0:
[#9](https://github.com/saulob/alienation-pc/issues/9) (Linux crash in the first mission) and
[#10](https://github.com/saulob/alienation-pc/issues/10) (RTX 3090 particle GPU hang) were fixed by v0.1.1, and the
reporter of [#2](https://github.com/saulob/alienation-pc/issues/2) (left stick diagonals) no longer sees it.
[#4](https://github.com/saulob/alienation-pc/issues/4), [#8](https://github.com/saulob/alienation-pc/issues/8) and
[#11](https://github.com/saulob/alienation-pc/issues/11) received no change in this release.

### Bug Reports

| Report ID | Symptom | Fix | Status | Evidence |
| --- | --- | --- | --- | --- |
| ALN-AWMHBY | Steam Deck slow motion in gameplay | Original 30 FPS gameplay restored, one Frame rate setting | Fixed, awaiting reporter confirmation | Game timing checked on all three executables; frame pacing tests |
| ALN-X3L4LH | GPU assertion on Pripyat (RTX 2060 SUPER) | Depth redirect only when the image holds the texture's levels and layers | Fixed, awaiting reporter confirmation | Regression test with the report's image shapes |
| ALN-SWYMQ3 | Device lost on NVIDIA near an image copy | 3D image copy bounds fixed; the reported copy was in bounds | Improved; device loss cause unproven | Copy bounds regression test |
| ALN-BCTMSR | Slowdown in stage 2 (RX 6800, 4K) | Window clear skipped when covered; GPU waits per site | Improved; no port defect proven | Presentation tests |
| ALN-8EWF87 | Linux flip-wait timeout at high frame rates | Repeats kept inside the refresh interval; flip stall report | Improved; cause unproven | Stall diagnostics tests |
| ALN-S396F4 | Device lost after long play (Vulkan layer injected) | Whole log lines, injected layers listed | Diagnostics only | Crash trace tests |
| ALN-PJ28VW | Device lost on Intel Arc | Timed, summarized GPU trace | Diagnostics only | Crash trace tests |
| ALN-JBAVZY | AMD invalid read after a restart | Fault address mapped to buffers; shader cache state reported | Diagnostics only | Crash trace tests |
| ALN-EXMWMN | Linux freeze during explosions | The stuck worker and its wait chain named in the log | Diagnostics only | Wait chain tests |
| ALN-VECBNJ | Steam Deck stalls after saving | Save phase and stall resume lines | Diagnostics only | Save data and stall tests |
| ALN-7E2Z9T | Linux red render artifacts | One texture cache line a minute, evictions classified | Diagnostics only | Texture cache tests |

Reports listed in the [v0.1.1 notes](https://github.com/saulob/alienation-pc/releases/tag/v0.1.1) received no new change, except ALN-GLZYXD, whose crash trace now keeps
a failure on the presentation timeline apart. ALN-S44D4A, ALN-CGRZLW and ALN-87B4EJ remain unresolved.

## Supported builds

| Build | Region | Installation | Notes |
| --- | --- | --- | --- |
| CUSA00062 1.00 | EUR | base package | DLC Inactive; no local co-op |
| CUSA00062 1.06 | EUR | base package + official 1.06 update | DLC, local co-op; the update can be removed |
| CUSA00062 1.06 | EUR | complete 1.06 package | runs as 1.06; no update to install or remove |
| CUSA04430 1.00 | ASIA/KR | base package | no DLC, no local co-op; Voice-Over Language text fix |

All three game executables get the same fixes and the same cheats. Differences are the original game's own: only
CUSA00062 1.06 has local co-op, DLC and the Store button; Asian Menu Buttons exist on 1.06 and ASIA/KR; the
Voice-Over Language text fix is for ASIA/KR. The USA release (CUSA04181) is not supported.

### DLC compatibility

All packages are European CUSA00062 add-ons and need CUSA00062 1.06 (official update or complete package), on
Windows, Linux and the Steam Deck alike.

| Add-ons | Packages | Status |
| --- | --- | --- |
| Weapons: The Devastator, The Collapser, Vortex Grenade, Primary Weapon Hack, Weapons Supply Pack | 5 | Recognized and installed; in game not confirmed |
| Bullet colours: Lava, Amaranth, Topaz, Bullet Colours Pack | 4 | Recognized and installed; in game not confirmed |
| Armour paints: Black, Gold, Chrome, Armour Paint Pack | 4 | Recognized and installed; in game not confirmed |
| Veteran heroes: BioSpecialist, Saboteur, Tank, Veteran Heroes Pack | 4 | Recognized and installed; in game not confirmed |
| Commando Voice (`ANCOMMSMSGPACK01`) | 1 | Recognized; no package was available to test it |
| Bundles: Conquerors Pack, Survivors Pack, DLC Season Pass | 3 | Recognized and refused: install the add-ons they contain |

"Recognized and installed" was tested automatically with synthetic packages; no real DLC package was installed in the
automated tests of this release.

## Validation

| Area | Result |
| --- | --- |
| Windows release gate (`tools\test.ps1 -Release`) | 115 passed, 0 failed, 0 not run, 879,339 counted checks, including both release artifact checks |
| Windows ZIP | Validated by the official packager and the release checks |
| Linux AppImage | Validated by the official packager and the release checks: built on Ubuntu 20.04 (glibc 2.31), every bundled program and library needing at most GLIBC 2.30, with the pinned AppImage runtime |
| All three builds | Patch sites, cheat sites, DLC support and game timing checked on the real executables and game data of every build |
| DLC | Synthetic and static tests passed; no real DLC package was installed by the tests, and DLC in real play is not confirmed yet |
| Cheats | Automated tests passed, including local co-op and the Online Play lockout; real play still needs confirmation on every supported build |
| Launcher, controllers and Options shortcut | Automated tests passed |
| Online and co-op | Loopback lobby with 2 to 4 modelled players and virtual controllers passed; the updated online service is deployed |
| RecompLauncher | Validation passed |
| Linux | The portable suites passed under WSL; the compiled Linux suites were not run, and validating the AppImage is not the same as playing on Linux |
| Steam Deck hardware | Not tested |

Automated tests do not replace play: the items marked as not confirmed above need real game sessions.

## VirusTotal

The exact final v0.2.0 release files were checked with VirusTotal before publication (results of 2026-11-28; engines
that do not support a file type are counted as not flagging it).

VirusTotal is an additional verification signal and not an absolute guarantee of safety.

| File | SHA-256 | VirusTotal | Result |
| --- | --- | --- | --- |
| `AlienationPC-v0.2.0-windows-x64.zip` | `86d680db453eb279b05f7a5694c43a7d4d43eb56d138602e804c952b3b5e7e50` | [VirusTotal](https://www.virustotal.com/gui/file/86d680db453eb279b05f7a5694c43a7d4d43eb56d138602e804c952b3b5e7e50?nocache=1) | 0 of 68 engines flagged it |
| `AlienationPC-v0.2.0-x86_64.AppImage` | `784919d74116b678f1741b1983d01906e0fd50456ad9da58a8ca9013ec2d482e` | [VirusTotal](https://www.virustotal.com/gui/file/784919d74116b678f1741b1983d01906e0fd50456ad9da58a8ca9013ec2d482e?nocache=1) | 0 of 68 engines flagged it |
| `alienation.exe` | `b1821193dbb1cf6655fc61d0ffbc661dc852d143f29f41e0972c0567d949f24f` | [VirusTotal](https://www.virustotal.com/gui/file/b1821193dbb1cf6655fc61d0ffbc661dc852d143f29f41e0972c0567d949f24f?nocache=1) | 0 of 68 engines flagged it |
| `trg-updater.exe` | `daa4926ffcded981d70520caf0e6fe567df7247438e17dfb82f3c26ea1df7b1d` | [VirusTotal](https://www.virustotal.com/gui/file/daa4926ffcded981d70520caf0e6fe567df7247438e17dfb82f3c26ea1df7b1d?nocache=1) | 0 of 68 engines flagged it |

## Known limitations

- DLC items have not been confirmed in game, and DLC has not been run on Linux or the Steam Deck
- DLC exists only on CUSA00062 1.06: the 1.00 and ASIA/KR executables never ask for add-ons and do not have the
  scripts and content the European 1.06 update added for DLC. Extending DLC to other builds is being investigated for
  a later version; it is not part of v0.2.0. Bundle packages are refused, since the game uses only the add-ons they
  contain
- No Clip is confirmed only on Windows with CUSA00062 1.06; Add XP Multiplier (+1x) is not confirmed in game
- Add 10 Ability Points is not kept when the game is closed: the game stores no unused points and counts them again
  from your level and talent-point items. Upgrades bought with the bonus stay bought, so after a restart the tree shows
  0 unused points until levels earned later have repaid them (never a negative count)
- Issues [#7](https://github.com/saulob/alienation-pc/issues/7), [#8](https://github.com/saulob/alienation-pc/issues/8),
  [#11](https://github.com/saulob/alienation-pc/issues/11) and [#13](https://github.com/saulob/alienation-pc/issues/13)
  and the Bug Reports marked Diagnostics only above remain open
- Other causes of GPU device losses, especially on NVIDIA, may remain
- True Ultrawide: mission map markers may be shown in the wrong place
- Frame rates above 60 repeat the latest game frame; they do not create new frames
- Linux has no crash dump file; the crash is recorded in the session log
- Allow overlay programs is Windows only

## Downloads

### Windows 10 / 11 x64

[Download AlienationPC-v0.2.0-windows-x64.zip](https://github.com/saulob/alienation-pc/releases/download/v0.2.0/AlienationPC-v0.2.0-windows-x64.zip)

[Windows SHA-256 file](https://github.com/saulob/alienation-pc/releases/download/v0.2.0/AlienationPC-v0.2.0-windows-x64.zip.sha256)

`AlienationPC-v0.2.0-windows-x64.zip`: Windows 10 (1903) or 11, 64-bit, a Vulkan 1.3 driver and a processor with AVX
and LZCNT. Extract the ZIP into a writable folder and run `alienation.exe`.

### Linux x86-64 / Steam Deck

[Download AlienationPC-v0.2.0-x86_64.AppImage](https://github.com/saulob/alienation-pc/releases/download/v0.2.0/AlienationPC-v0.2.0-x86_64.AppImage)

[AppImage SHA-256 file](https://github.com/saulob/alienation-pc/releases/download/v0.2.0/AlienationPC-v0.2.0-x86_64.AppImage.sha256)

`AlienationPC-v0.2.0-x86_64.AppImage`: a native x86_64 AppImage, without Wine or Proton, built on the Ubuntu 20.04
(glibc 2.31) baseline, with a Vulkan 1.3 driver. Make it executable and run it; game data, DLC, saves and logs stay
beside the AppImage, never inside it. Linux has had less real-hardware testing than Windows, and the Steam Deck has not
been tested on hardware. The Steam Deck remains experimental.

Installation is described in the [README](https://github.com/saulob/alienation-pc#readme).

## SHA-256

| File | SHA-256 |
| --- | --- |
| `AlienationPC-v0.2.0-windows-x64.zip` | `86d680db453eb279b05f7a5694c43a7d4d43eb56d138602e804c952b3b5e7e50` |
| `AlienationPC-v0.2.0-x86_64.AppImage` | `784919d74116b678f1741b1983d01906e0fd50456ad9da58a8ca9013ec2d482e` |
| `alienation.exe` | `b1821193dbb1cf6655fc61d0ffbc661dc852d143f29f41e0972c0567d949f24f` |
| `trg-updater.exe` | `daa4926ffcded981d70520caf0e6fe567df7247438e17dfb82f3c26ea1df7b1d` |

The `.sha256` files attached to the release contain the ZIP and AppImage hashes in the form `<sha256>  <file name>`.
`alienation.exe` and `trg-updater.exe` are the programs inside the Windows ZIP.

## Thank you

Thank you to @jkrucken, @Ultimanubis, @ninjabcn-arch, @CiDHemS, @jusseppe88, @xLanceLM, @nbesnerson, @ewing002,
@thundderbird and @Mnotia for their Issues, retests, logs, analysis and pull request, and to everyone who sent Bug
Reports after v0.1.1.

## Licence

Unchanged: the port's own code is GPL-2.0-or-later and its libSceJson2 code GPL-2.0-only; third-party components keep
their licences (the `licenses` folder of each download).

## Compare changes

[View the complete v0.1.1 to v0.2.0 comparison](https://github.com/saulob/alienation-pc/compare/v0.1.1...v0.2.0)
