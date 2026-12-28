<div align="center">

# Alienation - PC Port

### Alienation, Housemarque's PS4 twin-stick shooter, running natively on Windows, and experimentally on Linux and Steam Deck, with online and local co-op, the TRG launcher and modern PC graphics options

[![Latest release](https://img.shields.io/github/v/release/saulob/alienation-pc?style=for-the-badge&label=release&color=19B7A5&labelColor=071217&include_prereleases&cacheSeconds=300)](https://github.com/saulob/alienation-pc/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/saulob/alienation-pc/total?style=for-the-badge&color=19B7A5&labelColor=071217&cacheSeconds=300)](https://github.com/saulob/alienation-pc/releases)
![Platforms](https://img.shields.io/badge/platforms-Windows%20%7C%20Linux%20experimental%20%7C%20Steam%20Deck%20experimental-00acc1?style=for-the-badge&labelColor=071217)

<a href="https://recomplauncher.com/game/alienation-pc"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

<sub>The original Alienation PS4 x86-64 game code runs on the PC with a replacement for the PS4 system libraries and a Vulkan renderer derived from <a href="https://github.com/shadps4-emu/shadPS4">shadPS4</a>. <b>The game itself is not included</b>: bring your own legally obtained, supported Alienation PS4 package.</sub>

</div>

<img width="1348" height="798" alt="2026-11-13_18-02_1" src="https://github.com/user-attachments/assets/b110fe21-432e-4950-bfeb-752fd683168a" />

## Status

- **v0.3.0 is the current release** (see [docs/releases/v0.3.0.md](docs/releases/v0.3.0.md)); v0.1.0 was the first public release.
- **Windows is the primary tested platform.** The Linux x86_64 AppImage and Steam Deck support are **experimental**: they are checked headlessly, but have not been tested on Steam Deck hardware.
- **Vulkan is the only supported release renderer.**
- **Online 2-player** gameplay has been tested by hand. **3 and 4-player** online protocol and session paths are validated headlessly and have had less manual gameplay testing.
- **Local co-op** is available on CUSA00062 1.06 only.

Release notes, including known issues: [docs/releases](docs/releases).

## Features

- **Native PC port**: the game's own x86-64 code runs directly on the PC. It is not an emulator, and on Linux it needs no Wine or Proton
- **Online co-op for 2 to 4 players** through the game's own squad menus, with no PlayStation Network account. See [Online Co-op](#online-co-op)
  - **Public Lobby** and public rooms, **Friends**, **Friend Codes** and **friend requests**, **invites** and **Accept and play**
  - **Direct P2P gameplay** with **automatic relay fallback**, and **Windows / Linux cross-platform** online play
- **Local co-op for up to 4 players** on CUSA00062 1.06. See [Local Co-op](#local-co-op)
- **DLC installation** from your own packages: 18 European add-ons on CUSA00062 1.06. See [DLC support](#dlc-support)
- **Cheats** for offline and local play, including No Clip and Movement Speed. See [Cheats](#cheats)
- **Built-in Bug Report page** with a previewed, filtered log. See [Bug Report](#bug-report)
- **4K internal render resolution** (480p to 4K), separate from the window size
- **True Ultrawide** (experimental) with 21:9 and 32:9
- **One Frame rate setting**: 30 FPS (Original), 60 FPS, and 90 / 120 / 144 / 165 / 240 / Unlimited with repeated frames. See [Frame rate](#frame-rate)
- **Vulkan**, **SMAA**, **FSR 1** with **RCAS**, **anisotropic filtering** and **VSync**. See [Graphics and display](#graphics-and-display)
- **Xbox prompts**, **PlayStation and Xbox controllers** and **keyboard**
- **Skip Intro**, and **Exit Game** as the last row of the Options and Select Campaign menus, in the game's language
- **Unlock UNX Assignments Early**: an optional Gameplay setting, off by default, that shows BATTLES > UNX ASSIGNMENTS before World Level 2. It is not a cheat: it only lowers the game's own world level checks for that screen, never changes a save and never marks a character as modified. The assignments themselves need **Online play** On. See [UNX Global Matrix](docs/UNX.md#unlock-unx-assignments-early)
- **Rankings**, on the launcher's Rankings page: the Country, Ark Ship, Invasion and League rankings of the original game, read from the same online service the game uses (see [Rankings](#rankings))
- **Trophies**, local and offline on this PC, on the launcher's Trophies page
- **Portable saves**: the game, saves, settings and logs stay beside the program
- **Built-in updater** that offers new releases from this repository and never touches the game, saves or settings
- **TRG launcher** that installs the game from your own `.pkg`, installs and removes the 1.06 update, and remembers its window position
- **Asian Menu Buttons** option (Circle confirms, Cross cancels) for CUSA04430 and CUSA00062 1.06, and a Portuguese voice-language text correction on ASIA/KR
- **18 text languages** on the 1.06 and ASIA/KR builds. See [Languages](#languages)

## Graphics and display

- **Windowed** and **Borderless Fullscreen**, switched with **F11** while playing
- **Window size** is the requested Windowed size, and every standard size stays selectable. If it does not fit the selected monitor the game opens a smaller window that does, and the saved choice is not changed
- **Monitor selection** and **graphics card selection** (any Vulkan graphics card the renderer can use)
- **VSync** on or off
- **Render resolution**: 480p, 720p, Native 1080p, 1440p, 1800p and 4K, the game's internal render resolution rather than window scaling
- **Aspect Ratio**: 16:9, 16:10, 21:9, 32:9, 4:3 and 5:4
- **True Ultrawide** (experimental): 21:9 and 32:9 show more of the world at the sides instead of stretching the picture
- **FSR 1** upscaling and **RCAS** sharpening
- **SMAA** anti-aliasing and **anisotropic texture filtering**
- **FPS counter** (**F2**), and frame rate and render resolution in the window title
- **Vulkan** is the only renderer

### Frame rate

The **Frame rate** option (Gameplay page of the launcher and of the in-game Options menu) is the only frame rate setting:

| Choice | Gameplay | Shown |
| --- | --- | --- |
| **30 FPS (Original)**, the default | 30, as on the PlayStation 4 | up to 30 a second, in menus too |
| **60 FPS** | 60 | up to 60 a second |
| **90, 120, 144, 165, 240 FPS** or **Unlimited** | 60 | the chosen rate, by repeating the latest frame |

30 FPS is the original game speed and is recommended for better stability and fewer slowdowns; higher frame rates require more performance. With 30 FPS, menus and loading screens run at 30 as well (the PlayStation 4 shows them at 60), at their normal speed, also under a frame limit or frame generation that shows 30 new frames a second.

The game keeps its normal speed when the picture falls below the chosen rate: it runs up to three more steps of its own in a frame that took too long. 30 FPS (Original) does the same below 30 and stays at 30 steps a second. There is no setting for this. It works down to about 15 FPS with 60 FPS and about 10 with 30 FPS (Original), needs a processor with time left for the extra steps, and does not raise the frame rate: in the heaviest fights a slower processor can show fewer frames to keep the speed. When the processor itself cannot keep up, or below those rates, the game still slows down.

Above 60 the game still makes 60 frames a second and **repeats the latest one**: there is **no interpolation**. Repeats never go beyond the display's refresh, where a repeated image can no longer be seen (480 a second for Unlimited when the refresh is unknown). In the in-game menu, moving between 30 and a faster choice applies after a restart; the rest applies at once. A setting from an older version that no choice matches (for example 30 FPS gameplay shown at 30 or 120) is kept, shown as Custom, until you pick a choice. The window title and the frame counter show the game's own frame rate, with the presented rate in brackets when it differs: `FPS: 60.00 (presented 144.00)`. An overlay that counts presents (MangoHud, Steam) counts the repeats too, so its number is not the game's frame rate.

## Download and install

Download from the [latest release](https://github.com/saulob/alienation-pc/releases/latest); each file has a `.sha256` beside it. **No game files are included.** Both platforms need a processor with AVX and LZCNT (Intel Haswell, AMD FX or newer) and a Vulkan 1.3 driver.

**Windows 10 (1903) or 11, 64-bit:** `AlienationPC-v<version>-windows-x64.zip`

1. Extract the ZIP into a folder you can write to (not Program Files).
2. Run `alienation.exe`. The launcher opens.
3. On the Play page press **Install game...** and choose **From PKG...** or **From extracted folder...**. When it says Ready to play, press **PLAY**.

If an installation is refused, the launcher says why: the package or folder is missing, cannot be read or is a link, the port's `game` folder cannot be written, is a link, has another folder mounted in it or holds files of something else, or the drive is full. The log has the details, and **Bug Report** can send them without your folder names. Your packages, extracted folders and an earlier installation are left as they were. Keep your own files out of the `game` folder. The port refuses to replace or remove a version when it finds others there; in a version installed by v0.3.0 or earlier, which has no list of its files, it moves whatever it does not recognize to a folder ending in `.kept-files` beside that version and tells you where. Game files you changed are kept the same way in every version.

If the launcher window does not open or draws incorrectly, start the program with `--launcher --launcher-renderer software` (a shortcut's Target on Windows, Launch Options on Steam). The launcher then draws with software rendering for that start only and skips the graphics card detection; nothing is saved and the game itself is not affected. The launcher opens without a working Vulkan driver too, so its settings stay available; only **PLAY** needs Vulkan.

**Linux x86_64 (experimental):** `AlienationPC-v<version>-x86_64.AppImage`. See [Linux and Steam Deck](#linux-and-steam-deck).

**Steam Deck (experimental):** the same AppImage, set up in Desktop Mode. See [Linux and Steam Deck](#linux-and-steam-deck).

The built-in updater offers new releases from this repository and installs them without touching the game, saves or settings. How releases are built, checked and installed: [docs/release.md](docs/release.md).

## Supported builds

| Build | Title ID | Version | Packages | Content ID | eboot.bin SHA-256 |
|---|---|---|---|---|---|
| CUSA00062 1.00 · EUR | `CUSA00062` | 1.00 | base | `EP9000-CUSA00062_00-ALIENATIONGAMEEU` | `f5f41f870db752add56920c5538441bc3750b1442f69c1de3895ee282887d855` |
| CUSA00062 1.06 · EUR | `CUSA00062` | 1.06 | base + official update, or the complete-package form | `EP9000-CUSA00062_00-ALIENATIONGAMEEU` | `c65c18865691d7288055cae70af983aa86898d59936976ef12f5eb033eda7243` |
| CUSA04430 1.00 · ASIA/KR | `CUSA04430` | 1.00 | base | `HP9000-CUSA04430_00-ALIENATIONGAMEKR` | `11928457792fdba30aee3ceb9f5fb300bac720d0f3c1774825a8380a2dc9b72e` |

The **USA release (CUSA04181) is not supported**: no game data of it was available to verify.

The `HP` publisher prefix and `KR` suffix of CUSA04430's content ID identify an Asian (Korean) release, whatever name the package file has. Other builds are refused with a message saying what was found.

Each build is installed in its own folder (`game\prepared\<TITLE_ID>-<version>`); choosing the package of an installed build again makes it the active one. The launcher checks the package's metadata and the executable's hash before installing, so an unsupported build is refused. When the refused package or folder is another version of Alienation, the launcher reads it in place, writes a diagnostic report to the log and installs nothing; sending that log with **Bug Report** is the first step toward supporting the version. No game file is ever sent. See [Unsupported builds](docs/GAME_BUILDS.md#unsupported-builds). The complete-package form holds the base game and the 1.06 update in one package: same executable and game data, installed with **Install game** and run as CUSA00062 1.06. It is not a separate build.

Every build has the same port features, each on its own verified code. Menus confirm with Cross (A) and cancel with Circle (B) by default; **Asian Menu Buttons** (Controls page) switches CUSA00062 1.06 and CUSA04430 to Circle confirms and Cross cancels, the PS4 Asian convention, without changing gameplay buttons or prompt style. [docs/GAME_BUILDS.md](docs/GAME_BUILDS.md) has the parity table, how each entry is verified and what is still untested in game. The port also opens the Leagues in CUSA00062 1.00 and CUSA04430 and gives them official corrections of the later updates, the higher hero level cap among them, and the three difficulty levels above Hard: Expert, Master and Legendary. In CUSA00062 1.00 Triangle on BATTLES now makes a squad before a mission is chosen, as in the later builds. CUSA00062 1.00 and 1.06 share one save: each keeps its own state of a character, so you can go from one to the other and back without losing progress; what stays exclusive to 1.06, such as local co-op and DLC, is in [docs/BUILD_PARITY.md](docs/BUILD_PARITY.md).

### Installing an update

Install the base game first (**Install game...**), then press **Install update...** on the Play page and select the update package. The launcher checks the package's metadata (title, update category, version), refuses a base package, another title's update or an older update before writing anything, lays the update over the installed base in a staging folder, checks it and builds its boot image, and only then switches to it. A failed or cancelled update leaves the installed game as it was. Saves and settings are never touched. **Remove update** returns to the base game.

A complete 1.06 package already holds the update: install it with **Install game**. Install update then refuses the official 1.06 update before changing anything ("This game already contains version 1.06"), and Remove update is not offered: there is no separate update layer.

## DLC support

v0.2.0 installs Alienation DLC from the launcher. **You need your own legally obtained DLC packages (`.pkg`); no DLC
files are included.** The installer checks each package's identity (title, region, publisher, content ID) and whether
the game can use it before anything is written. Installed add-ons stay separate from the base game, the update and your
saves, under `game\addcont\CUSA00062\`, and updating the port keeps them.

| Build | DLC |
| --- | --- |
| CUSA00062 1.00 (EUR) | **Not supported**: this executable never asks for add-ons; DLC installed under 1.06 is kept and shown as Inactive |
| CUSA00062 1.06 (EUR), base + update | **Supported**: 18 add-ons |
| CUSA00062 1.06 (EUR), complete package | **Supported**, the same as the official 1.06 |
| CUSA04430 1.00 (ASIA/KR) | **Not supported** by the executable recognised today; European DLC is refused |

The 1.00 builds do not have the scripts and content the European 1.06 update added for DLC: there is nothing a
"purchased" answer alone could unlock there. Extending DLC to other builds is being investigated for a later version;
it is not part of v0.2.0.

- **Windows:** the installer and the game's DLC support are available.
- **Linux:** the same installer and runtime as Windows; DLC in real play and the compiled Linux tests are still to be
  confirmed.
- **Steam Deck:** the same AppImage as Linux, not yet confirmed on Steam Deck hardware.

The installer and the game's per-add-on answer are tested automatically; the DLC items have not yet been confirmed in
real play, so Bug Reports about DLC are welcome.

**Where:** the **DLC** page, directly below **Play** in the launcher sidebar.

- **Install DLC...** installs one package; **Install all from folder...** installs every recognised package of a
  folder and ends with a summary (Installed, Already installed, Unknown, Failed and, when there are any, Bundles
  skipped).
- The **Add-on packages** list shows each add-on as **Installed**, **Not installed** or **Inactive** (installed, but
  the active build cannot use it), and a bundle folder left by an earlier version as **Not used**. The card shows how
  many of the 18 are installed.
- **Remove** on a row, or **Remove all**, removes installed add-ons; installing a package again later works as the
  first time. Close the game before installing or removing DLC.
- Bundle packages (Conquerors Pack, Survivors Pack, DLC Season Pass) are refused: the game uses only the add-ons they
  contain, which come as packages of their own.

Details: [docs/DLC.md](docs/DLC.md). Build differences: [docs/GAME_BUILDS.md](docs/GAME_BUILDS.md).

## Online Co-op

Alienation's own online co-op works over the Internet for **2 to 4 players**, as on the PS4. **No PlayStation Network account is needed.**

The launcher's **Online** page provides:

- an **Online play** switch (with it Off the game runs fully offline) and your **Online name**
- your **Friend Code**, **Friends** and **friend requests**
- **Hosting Preferences** (Online > Settings): **Default Visibility** and **Allow Invasion**, saved with Use Game Setting as the default. They are the starting choice of the mission screen and of the squad it creates, applied when the game starts with Online play on (the saved game options are not changed); the options in the game stay changeable and keep your change until you restart the game. Hardcore invasion cannot be turned off, and Invite Only missions never allow it. Not yet verified in a running game
- the **Lobby**, one list of players and the public squads they host, with **Join**, each squad's invasion state (Invasion Allowed, Disabled or In Progress), **Invade** (see below) and **Add Friend**
- **Connection status** and a **Connection test**
- **invitations**, with **Accept and play**

How it works:

- The port's online service (running on Cloudflare) handles your online identity, Friend Codes and friends, who is online, squads, invitations and finding squads. The game's own network code runs unchanged.
- Gameplay goes **directly between the players' PCs** (P2P). Only when two players cannot connect directly does the service relay that one connection, **automatically**.
- **Windows and Linux players can play together.**
- Only matching game builds meet: **CUSA00062 1.00**, **CUSA00062 1.06** and **CUSA04430 1.00** never meet each other, because the game needs the same executable on every PC. On **1.00** and **CUSA04430** every player also needs a version of the port with the six difficulty levels; v0.3.0 and earlier do not meet it there.

### Playing online

1. In the launcher, open **Online** and turn **Online play** On.
2. Choose your **Online name**; your **Friend Code** stays the same when you rename.
3. Run the **Connection test** once (PLAY waits for it while Online play is On). **Connection status** shows Lobby, Public, Direct, Router and Relay; Ready with the relay available still plays when a direct connection cannot.
4. Add friends with their Friend Code on the **Friends** tab; they accept your request.
5. In game, create a squad and use **Invite friends**, or join one. A friend's invitation appears in game (**Join squad** / **Decline**) and in the launcher (**Accept and play**). **Join** on a friend's squad or on a public room starts the game and enters that squad.

In game, the squad menus offer Create Squad, Join Squad, Friends only, Invite only and Invite friends.

**Invasion (player versus player):** the game's own invasion, served by the port's online service. Only the host's game decides whether its squad can be invaded: its in-game invasion option, which starts from the launcher's Hosting Preferences and then follows any change made in the game. Only a Normal mode character invades, Hardcore, Friends Only and Invite Only squads are never invaded, a squad has at most one invader, and only a verified character without cheats may invade. A cooperative Join never depends on the invasion setting.

- **In the launcher:** the Lobby's **Join** and **Invade** on a public squad start the game and enter it, cooperatively or as its invader. **Find Invasion** beside Refresh lobby lists only the squads you can invade (in 1.00 and the KR build only squads of one or two players; in 1.06 the host's level must be known and yours at most one above it); you choose one with its **Invade**, nothing starts by itself. Hover a disabled Invade to see why.
- **In the game:** on the Battles world map and the regional map, other players' public squads appear on their mission's **JOIN OR START A NEW MISSION** screen. Cross (A with Xbox button prompts) joins a squad, Square (X) invades it with Invade Mission; the game applies its own conditions (world level, members, and in 1.06 the host's level). As in the original game there is no global search of its own in the game.
- **Gameplay:** the invasion match is the game's own PvP. When the invader leaves, the squad's seat is released and it can be invaded again. The game submits its own Invasion and Defense scores; the online service stores one only for a player it admitted on that side of an invasion. An Invade is never turned into a cooperative Join. If an Invade is refused, you can still join that squad yourself right away: accept an invitation to it in the game, or close the game and use **Join** in the launcher. If you accept an invitation while an Invade is still joining, that Invade is cancelled, opens neither Invasion board and you join the squad as a member. An Invade that loses its connection before the host lets you in opens neither board either.
- **Tested:** played by hand on Windows with CUSA00062 1.06, two independent game instances on one PC: squad discovery on the maps, Invade, the online service's admission of the invader, a direct P2P connection, the PvP match, the stored Invasion and Defense scores, the seat release, the online services reconnecting, each controller driving only its own instance, and cooperative Join. Not yet played: two PCs over the Internet, CUSA00062 1.00 and CUSA04430 1.00 (covered by automated tests only), Linux and DLC content.

**Testing notes:** online 2-player games have been played by hand. Squads of 3 and 4 players are verified headlessly (protocol, rooms, invitations, relay) and have had less manual gameplay testing. Weekly missions (TSS) and the UNX global missions are unavailable; the UNX online missions (the squads the Battles map lists while UNX is online) are served by the port's online service and were seen live in the CUSA00062 1.06 invasion test. Technical details and known limits: [docs/ONLINE.md](docs/ONLINE.md).

<img width="1344" height="795" alt="2026-11-13_18-06" src="https://github.com/user-attachments/assets/d945d243-91bb-44ab-b114-f2f52b2ac0e3" />

## Rankings

The launcher's **Rankings** page (below **Online**) shows the original game's rankings. It reads the same online service and the same data as the in-game RANKINGS screens, so equal filters give equal results in both. It needs **Online play** On: with it Off, nothing is sent and no account is registered.

Above the tabs, summary cards show **Ranked Countries**, your **Country Rank**, your **Current League** and your **League Rank**; a card the service has not answered is left out, never shown as zero. The tabs, the time of the last update and **Refresh** share one row. Ranking tables mark places 1 to 3 with gold, silver and bronze medals, your own row with a star, and use **Show Me** to jump to your entry. Every ranking lists only verified characters (**Clean Play Only**).

- **Country**: a **Your Country / Region** card, then Rank, flag, country or region name and Average XP. Your country is the one saved on the Online page; it is never guessed. The average is per ranked player over all counted missions; no weekly period applies.
- **Ark Ship**: a compact filter row (**Squad Type**: 1 Bio-specialist, 1 Tank, 1 Saboteur, 2, 3 and 4 Players; **Normal** or **Hardcore**; **Global** or **Friends Only**), cards for your rank, score, date and the number of ranked players on that board, then Rank, Player, Score and Date. The original board title is "Mothership rounds cleared"; the column is Score.
- **Invasion**: the same layout for the two Invasion boards (**Invasion** and **Defense**) with **Global** or **Friends Only**. Both boards have stored a score in a manual test (see Invasion above for what was tested); a submission the service answers is not always a stored score.
- **Leagues**: cards for your current league, your rank, the round countdown and your zone, the group's table with its Promotion, Staying and Relegation zones, and a compact league ladder beside it (a row above it when the page is narrow or the XP is very long) with yours highlighted, higher leagues first. The nine tiers carry the game's own names for the game version the launcher is set to: Bronze, Silver, Gold, Platinum, Diamond, Warrior, Expert, Master and Elite for 1.06, and Recruit, Trainee, Grunt, Fighter, Soldier, Warrior, Expert, Master and Elite for the Asian build; CUSA00062 1.00, which only numbers them, gets the names of 1.06. The game's own League screen opens in every version while Online Play is on: 1.00 and the Asian build contain it, and the port switches it on. Players of the three versions share the same leagues, and missions finished online in any of them count. In 1.00 the game itself calls the tiers TIER0 to TIER8. Names are the English ones. Promotion rewards are applied by the game itself, and league emblems are game artwork that is not shipped or shown. League XP is shown in full here and on the game's own League screen, also above 2,147,483,647, where version 0.3.0 stopped, and a long number is drawn smaller instead of covering the player's name; this is automatic, has no setting and changes no XP, placing or reward. A single mission still counts up to 2,147,483,647 XP.
- **My Records**: your online name, country and character status (verified, not verified or modified), cards for your country ranking, current league, league position and score, the Ark Ship and Invasion boards you are ranked on, ranking eligibility and Share statistics, and the Ark Ship and Invasion results the service holds for you. Alienation keeps no separate local ranking records.

Refresh: the page reads the service when it opens and when a filter changes, and the **Refresh** button reads it again; there is no background polling. Pages show 20 entries. An empty board shows an empty state; a board is valid when nobody has ranked on it yet. The league countdown uses the service's clock and runs locally; the league is read again when its round ends.

Who is ranked: only a character the game saw being created (verified) while **Share statistics** (Online page) is On. Older saves, characters touched by a cheat or an editor, and players who keep statistics private are saved but never ranked. Version 0.3.0 could mark a character as modified although no cheat was used: the game was simply played and saved with **Online play** off. Such a character is recovered **once**, by itself, the first time it signs in with **Online play** on after you update, however long that takes. If you play on several computers, update each of them; they share that one recovery, and missions of the character count only from an updated computer. Its next missions count again if the service had counted missions of it, or had it as verified, before the mark; any other character goes back to not verified. Missions played while it was marked are not added afterwards, and saves, levels and equipment never change. A cheat used from then on marks the character for good. Do not go back to version 0.3.0 with a recovered character: it marks the character again on that computer, and nothing can tell that mark from a cheat's. Turning **Share statistics** off hides your entries from everyone's boards without deleting anything; turning it on again shows them again. While the launcher is online, a change is sent to the service at once; otherwise it reaches it when the game next signs in. The page only reads: it can never submit a score or change eligibility. Other players see your online name, country, rank and score, never your friend code, account token or saves. Details: [docs/UNX.md](docs/UNX.md#rankings-page).

## Controllers

Xbox, PlayStation and other controllers that SDL3 knows work without setup, and so does the keyboard. If a controller does nothing, look in the log for `joystick without a gamepad mapping`: SDL sees the device but has no mapping for it, and the line gives its name, GUID and VID:PID. Add a standard [SDL GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB) line for that GUID, ending in `platform:Windows,` or `platform:Linux,`, to `user/gamecontrollerdb.txt` (beside `alienation.ini`) and restart the game. The file is optional, and a mapping set in `SDL_GAMECONTROLLERCONFIG` takes priority over it. The game never guesses a mapping.

Controllers and the keyboard act only in the game window that has the focus. In an unfocused window held buttons, sticks and triggers read as released, and online play keeps running; after returning, release a button before it counts again. This does not apply under Gamescope (Steam Deck Game Mode), or when `SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1` is set. The game log records button changes automatically (`PadTrace` lines: time, process, controller, window focus), a few changes per line; a Bug Report keeps only the most recent ones.

**Mouse aiming** is off by default. Turn it on in the launcher's **Controls** page, **Mouse**, or in game in the F1 menu's **Controls** page; it applies at once. Player 1 then aims with the mouse cursor, shown as a crosshair during play, while movement stays on the keyboard or the left stick. Moving the mouse or clicking takes the aim; moving the right stick, or holding a right stick key (the arrow keys by default), takes it back, and letting the stick go does not return it to a mouse left still. The left button shoots (R2) and the right button is melee (R1); both, the middle button, the two side buttons and the wheel can be bound to any controller button or to none. Player 1 is the first controller's player and the one the keyboard plays. In the game's own menus (pause, inventory, map, shop) the mouse does not move the right stick, and a click made in the F1 menu never reaches the game. Offline and online, the aim follows the character's place on screen, taken from the game's own camera, also at the edges of a map where the camera stops. Mouse aiming is not a cheat: it never marks a character as modified.

The settings are saved in `alienation.ini` (`mouse_enabled`, `mouse_left`, `mouse_right`, `mouse_middle`, `mouse_x1`, `mouse_x2`, `mouse_wheel_up`, `mouse_wheel_down`). Advanced, edited there only and applied at the next start: `mouse_aim_height` (centimetres, 110 by default) is the weapon's height above the feet; where the character's place is not known (an unsupported build) the aim is measured from a fixed point of the image, moved by `mouse_aim_origin_x` and `mouse_aim_origin_y` (percent, 50 by default) and corrected for the camera's tilt by `mouse_aim_vertical_scale` (50 to 200, 100 by default).

**F1** opens and closes the port's Options menu in game, and so does a controller shortcut, **L3 + R3** by default. To stop opening it by accident in combat, pick another one in the launcher's **Controls** page, **Controller shortcuts**, **Options Menu Shortcut**: **L3 + R3 (Original)**, **View / Back + D-pad Up**, **L1 + D-pad Up**, **R1 + D-pad Up** or **Off**. With any choice other than L3 + R3, L3 and R3 pressed together are normal game input again; with **Off** no controller combination opens the menu and F1 still does. Each button alone always reaches the game; once the whole combination is held, the game does not see those buttons until each one is released. It is saved as `controller_options_menu` in `alienation.ini` (`l3+r3`, `back+dpad_up`, `l1+dpad_up`, `r1+dpad_up` or `off`; a missing or unknown value means `l3+r3`) and applies at the next game start. The Options menu's Controls page shows the shortcut in use.

**Visual Diagnostics** records extra rendering information continuously while it is On, until it is turned Off or the game closes, to send with **Bug Report** when graphics flicker, effects stay on screen or go missing. The first press starts a detailed capture immediately and periodic samples run automatically; it writes a compact timeline of the whole session into the game log itself (`VISUAL DIAGNOSTICS CHECKPOINT` every 10 seconds, `VISUAL DIAGNOSTICS ANOMALY` as each finding happens, between `SESSION BEGIN` and `SESSION END`); Bug Report includes it, and nothing is sent automatically.

The game also watches its own frame rate all the time, with no setting: when gameplay runs 15% below the game's own frame rate (warning) or 30% below it (severe), or a single frame takes about twice its time or longer, it writes a `PERFORMANCE INCIDENT` block into the log with the 5 seconds before and after, the slowest frames and the measured costs (GPU waits, texture uploads, pipeline compilation, file reads, save data); a period without any frame is written while it lasts (`PERFORMANCE STALL ONGOING`), and videos, an unfocused or minimized window are told apart. Bug Report includes these too. Press **F3** during gameplay to start recording (an indicator stays in the top right corner), keep playing until the problem appears, then press **F3** again to stop; the initial detailed capture and the automatic periodic samples are already in the log, so no menu or second action is needed. If recording is already On when the problem appears, turn it off and immediately on again to mark that period; the new activation starts another detailed capture and links both sessions. The session is never saved. The key is chosen in the launcher's **Controls** page, **Port hotkeys**, **Visual Diagnostics Shortcut**: **F3 (Default)**, **F4** to **F9**, **F12**, **Insert**, **Home**, **End**, **Page Up**, **Page Down** or **Off**; keys already used by a keyboard control or a port hotkey are not offered. It is saved as `visual_diagnostics_key` in `alienation.ini` (a missing or unknown value means `f3`) and applies at the next game start.

## Local Co-op

**CUSA00062 1.06**, installed from the official base + update or from a verified complete 1.06 package, has local co-op for **up to four players**: connect up to four controllers and press **OPTIONS** on another controller to join ("Join Local Co-op"). Each player gets their own class, gear and save. The first gamepad (or the keyboard) is player 1; further gamepads become players 2 to 4 in the order they connect.

Local co-op plays **offline**: the game itself leaves online play when a local player joins. CUSA00062 1.00 and CUSA04430 1.00 do not have it.

## Cheats

The launcher has a **Cheats** page and the game has a **Cheats** menu on **F10**. F10 is a configurable port hotkey on
the Controls page, and the F1 Options menu has the same page. The cheats are:

- Infinite Health, Infinite Ammo, Infinite Rush and Fast Cooldowns (Off / On)
- Add 10 Ability Points, Level Up (+1 Level) and Add XP Multiplier (+1x), one-shot actions in the in-game menus; each
  use of the last one raises the game's own XP multiplier (shown next to LEVEL) by 1x
- Movement Speed (Off / 2x / 4x)
- Damage Multiplier (Off / 2x / 4x / 6x / 10x / 100x)
- No Clip (Off / On): Player 1 walks through walls and obstacles without falling; chosen for one session (launcher
  or in game), never saved
- Stealth Mode (Off / On): local players are ignored by enemy sight and targeting

All settings are **Off** by default. The launcher saves the settings, not the actions; F10 changes last only for the
running session. They are
meant for offline and local play: **Online Play** (the launcher switch or `ALN_ONLINE`) keeps every cheat Off, and F10
then only says so.

**Status:** every row hooks the game's own scripts on all three builds, verified against the game files. All but
Add XP Multiplier (+1x) and Stealth Mode are confirmed in play; No Clip and Stealth Mode so far only on Windows with
CUSA00062 1.06. Details: [docs/CHEATS.md](docs/CHEATS.md).

## Bug Report

The launcher has a built-in **Bug Report** page.

- Nothing is sent automatically: a report goes out only when **you** press **Send report**.
- **Open preview** shows exactly what would be sent, including the log after the privacy filter, before you decide. Automatic filtering cannot promise to catch everything, so check the preview if you want to be sure.
- **My reports** shows the status of the reports you sent from this PC; that list exists only on this PC. A message from the developer is marked **New reply** until you open that report.
- When a possible fix is ready, the report shows **Awaiting player test** and asks **Did this fix the issue?** Answer **Yes, fixed** or **No, still happening**; only your answer is sent, with the launcher version and game build. If it still happens, **Send a new report** takes you back to the form so you can choose a current log.
- A crash dump goes only with the log of its own session, when you leave **Attach crash report** checked; if its upload fails, **Retry crash report upload** sends it to the same report.
- When the graphics driver supplies a fault binary for a GPU crash, the game saves it beside the session log as `<session>.gpufault.bin`, numbered when that name is taken. It stays on your computer and is never uploaded.

How reports work and what they contain: [docs/ONLINE.md](docs/ONLINE.md#bug-reports).

## Languages

The game's own text languages are used as the build provides them.

**CUSA00062 1.00 (15 text languages):** English, Brazilian Portuguese, Danish, German, Spanish, Finnish, French, Italian, Latin American Spanish, Dutch, Norwegian, Polish, Portuguese (Portugal), Russian and Swedish.

**CUSA00062 1.06 and CUSA04430 1.00** additionally provide **Traditional Chinese, Japanese and Korean**, **18 text languages** in total.

**Xbox prompts** work across every language and font each build supports. On ASIA/KR, the Portuguese Audio settings texts that cut a letter of "Inglês" are corrected.

## Linux and Steam Deck

Experimental. The AppImage is a **native x86_64 build with no Wine and no Proton**, using Vulkan.

- Built on an Ubuntu 20.04 baseline: needs **glibc 2.31** or newer
- If FUSE is unavailable, the AppImage **automatically falls back to extract-and-run**
- The game, saves, settings and logs are kept **beside the AppImage**, not inside the read-only image. Keep it in a folder of its own
- `--launcher` (or the desktop entry's **Show launcher** action) opens the launcher
- **Gamescope** (Steam Deck Gaming Mode) is detected; it paces presentation itself, so frame rates above the display's refresh may not show there. A frame limit below 60 set there or by another program, or a display slower than 60 Hz, shows fewer frames; it does not slow the game down
- The AppImage updates itself in place

```sh
chmod +x AlienationPC-v<version>-x86_64.AppImage
./AlienationPC-v<version>-x86_64.AppImage
```

**Steam Deck (experimental):** in Desktop Mode, download the AppImage into its own folder, make it executable (Properties, Permissions, Is executable), start it and install your package. Then add it to Steam with **Add a Non-Steam Game**. In Gaming Mode, put `--launcher` in its Launch Options when you need the launcher; L3 + R3 opens the Options menu in game (the launcher's Controls page can change or turn off this shortcut). The Linux and Steam Deck build is checked headlessly but **has not been tested on Steam Deck hardware yet**. Details: [docs/LINUX.md](docs/LINUX.md).

## Screenshots

<p align="center"><img src="assets/launcher/header-art-source.png" alt="Alienation PC launcher header art" width="100%"></p>

Project-owned launcher artwork. Gameplay screenshots will be added later.

## Building (Windows)

Requires MSYS2 CLANG64 (`C:\msys64` or `MSYS2_ROOT`). `tools\setup.ps1` reports what is missing.

```powershell
tools\build.ps1
```

The executable is `build\cmake\clang64\bin\alienation.exe`. Start it yourself; the launcher opens and installs the game from your package. Game logs go to `build\logs\alienation_NNN.log`, settings to `user\alienation.ini`. The build is incremental; `-Clean` rebuilds from scratch. Every build run writes one new, never overwritten log with the tool output, warnings, errors and the exit code: `build\logs\build\build_NNN.log`, or with `-Run` the session log `build\logs\alienation_NNN.log`, whose `[build]` section the game's `[run]` lines then continue.

## Testing

`tools\test.ps1` is the one focused validation command: it builds the test targets (incrementally) and runs every headless suite in sections (build and parity, core runtime, memory, graphics patches, controller and UI, game patches, cheats, save data, local multiplayer, online multiplayer, backend, packaging and install, final static checks), shows compact progress with an ETA from earlier runs, and ends with one result, the first cause of each failure and the full path of the complete log; the exit code is non-zero if anything failed or a dependency is missing. It needs the project `.venv` (`tools\setup.ps1 -InstallPython`), Node.js 22.13 or later and the prepared games in `game\prepared`; `-Packages <folder>` also checks your real `.pkg` files (read only), `-Filter <text>` runs only the matching suites, or those registered for a bug report when it is the report's name, `-Issue <numbers>` only those registered for one or more issues, `-List` lists them and `-Detail` (or `-Verbose`) prints their output. No game, launcher window, controller, audio or production service is used; real gameplay is still tested by hand. `-Release` also checks the packaged artifacts in `dist\`.

`tools\test.ps1 -Issue 26` builds and runs only what `tools\issues.json` registers for issue #26, on Windows and as native Linux programs in the WSL2 distribution [UbuntuBuild](docs/LINUX.md#ubuntubuild). Several issues go in one run, in any order: `tools\test.ps1 -Issue 25,11,23` runs a suite they share once, and the report has a result for each issue, which only its own and the shared suites decide. The counter-proofs are copies of the tested source with one deliberate change each: each has to break a check that the unchanged source passes, with the symptom of its change, and one that does not fails the run. An issue is PASS only if every one of its suites passed on both systems; where Linux is not available its suites count as failed, never as passed. `-NoBuild` compiles nothing and refuses programs older than their sources. `tools\test.ps1 -Filter BugReports01` does the same for a group of players' crash reports, `-Filter BugReports02` for reports about visual effects, `-Filter BugReports03` for reports about speed, `-Filter BugReports04` for league XP, `-Filter ParticleLoopHardening` for particle effects with broken records, and `-Filter ALN-G88X4L` for a single one; `tools\bugreports.json` registers the names.

Every run keeps its own folder, `build\logs\validation\run_NNN`: `validation.log` is the whole run in one file that can be shared (system, commit, full output of every suite, failures, skipped parts, timing), `summary.txt` and `summary.json` are the short versions, with the tables a suite reports (for issue #13 the GPU data downloads and waits of the simulated load before and after), and `suites\` has one log for each suite. The suites of the build and test scripts run once in Windows PowerShell 5.1 and once in PowerShell 7 when both are installed, whichever one starts the command, and the reports name the interpreter of each. `build\logs\validation\latest` is a copy of the last run. Passwords, tokens, keys, email addresses and personal folders are removed before anything is written, and nothing is uploaded.

## Building (Linux) and packaging

`tools/build.sh` builds on Linux x86_64 with Clang, CMake and Ninja; `tools/build.sh --test` is the Linux test gate (every portable suite, the Python and lobby suites, the platform parity summary). Development builds are `RelWithDebInfo`; the official packagers build `Release` and refuse a stale or differently configured build. `tools\package.ps1` makes the Windows ZIP, `tools/package-linux.sh` the AppImage (built on Ubuntu 20.04), and `tools\package-release.ps1` both in one run through WSL2. Nothing is published by these scripts. See [docs/LINUX.md](docs/LINUX.md).

## Layout

| Path | Content |
|---|---|
| `src/` | Loader and PS4 runtime (libkernel, libc contracts, threads, memory, files, audio, pad, save data, services) |
| `gpu/` | Video core (shadPS4-derived GNM to Vulkan), in-game overlay and options menu, AvPlayer on FFmpeg |
| `launcher/` | Launcher, package extraction and installation, boot image builder, settings |
| `scripts/` | Development-only Python tools (package inspection, extraction, boot image, import names) |
| `tools/` | Build, test, package and inspection scripts |
| `docs/` | Game builds, online, Linux, release and release notes |

## Sponsoring

Alienation PC is maintained and developed in my free time. If you enjoy the project or find it useful, consider supporting its continued development.

<p align="center">
<a href="https://github.com/sponsors/saulob" target="_blank"><img src="https://img.shields.io/badge/GitHub%20Sponsors-Sponsor-EA4AAA?style=for-the-badge&logo=githubsponsors&logoColor=white" alt="GitHub Sponsors"></a>
</p>

## Credits

- Alienation by Housemarque (2016), published by Sony Interactive Entertainment. This is an unofficial fan-made PC port. It is not affiliated with or endorsed by Housemarque or Sony Interactive Entertainment, and it contains none of their files.
- [shadPS4](https://github.com/shadps4-emu/shadPS4) for the Vulkan renderer, shader recompiler and GPU command processing the video core is built on
- [Dragon's Crown Pro PC](https://github.com/saulob/dragons-crown-pro-pc), the architectural foundation of the loader, runtime, launcher and renderer
- [TRG Launcher](https://github.com/TekRantGaming/trg-launcher) by TekRantGaming, the launcher interface
- [AnyPS5](https://github.com/boykopovar/AnyPS5) for the libSceJson2 code
- Dear ImGui, SDL3, FFmpeg and the other libraries the release includes; their licenses are in the `licenses` folder of each download and in [packaging/licenses/THIRD-PARTY-LICENSES.txt](packaging/licenses/THIRD-PARTY-LICENSES.txt)

## AI disclosure

AI tools were used to assist with code analysis, development, debugging and documentation. Changes were directed, tested and reviewed by the maintainer.

## License

Original code in this project is licensed under the GNU General Public License v2.0 or later (GPL-2.0-or-later). See [LICENSE](LICENSE). The libSceJson2 code ported from AnyPS5 is GPL-2.0-only where applicable.

Third-party components retain their respective licenses and notices. See [packaging/licenses/THIRD-PARTY-LICENSES.txt](packaging/licenses/THIRD-PARTY-LICENSES.txt).

No game files are included. Alienation and its assets are not covered by this project's license. This project is not affiliated with or endorsed by Housemarque or Sony Interactive Entertainment.
