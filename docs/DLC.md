# DLC

Install compatible Alienation add-on packages from your own legally obtained copy of the game. **No DLC files, game files or licences are included with this port.** Source `.pkg` files are only read and are never modified, renamed or deleted.

## Requirements

- Supported European game build: **CUSA00062 1.06** (installed from the official base + 1.06 update, or from a verified complete 1.06 package).
- **CUSA00062 1.00** does not activate DLC. If DLC was already installed under 1.06 and you switch back to 1.00, the files stay on disk and appear as **Inactive** in the launcher without being exposed to the game or deleted.
- Close any running game before installing DLC, then start or restart the game afterwards.
- The UPGRADES / STATUS screen of 1.06 no longer offers the Y PlayStation Store shortcut, which has nothing to open on PC. Purchased Content and its icons are unchanged.

## Using the DLC page

Open the **DLC** page (directly below **Play** in the launcher sidebar). The status card shows how many of the 18 European add-ons are installed, and the list below shows each add-on's state (**Installed**, **Not installed** or **Inactive**).

- **Install DLC...**: select a single `.pkg` (or `.PKG`) add-on package to validate and install.
- **Install all from folder...**: select a folder to scan its direct `.pkg`/`.PKG` files (non-recursive) and install recognized packages sequentially. Already installed packages are skipped, unsupported or failed packages do not discard completed installs, and a completion summary reports **Installed**, **Already installed**, **Unknown** and **Failed** counts, plus **Bundles skipped** when the folder holds a bundle package.

## Storage

Installed add-ons are stored separately from the base game, updates, settings and saves under:

```text
game/addcont/<TITLE_ID>/<ENTITLEMENT_LABEL>
```

For European Alienation, this is `game/addcont/CUSA00062/<ENTITLEMENT_LABEL>`. Each installation extracts into a temporary staging folder first and activates atomically once verified. Reinstalling an already valid DLC is a no-op, and existing incomplete or conflicting folders are preserved without being overwritten. Removing an add-on deletes only the files its installation wrote: anything else in its folder, and files you changed, move to `game/addcont/<TITLE_ID>-<ENTITLEMENT_LABEL>.kept-files`. In add-ons installed by v0.3.0 or earlier only the package's `sce_sys` files are recognized, so other files are kept too. The game is given no write access to these folders, and saves and user data are never touched.

The game is told about exactly the add-ons the launcher lists as **Installed**. A folder of a label that is not in the
catalog, for example one left by an earlier test build, is kept on disk but never reported to the game; the session
log names it, and it can be deleted by hand.

## What the game does with it

CUSA00062 1.06 asks for its add-ons one entitlement label at a time (`sceAppContentGetAddcontInfo`) and unlocks content
its own 1.06 scripts and data already hold; it never mounts or reads files from a DLC package. The port answers
"installed" for each label installed and active.

### Per build

| Build | Asks for add-ons | Add-on content in the game | DLC |
| --- | --- | --- | --- |
| CUSA00062 1.06, base + update | yes: `sceAppContentGetAddcontInfo` and a table of 18 labels | yes: the Devastator, Collapser, Vortex Grenade, bullet colours, armour paints, weapon hack, veteran heroes and commando voice, each behind its own entitlement check | **18 add-ons** |
| CUSA00062 1.06, complete package | the same executable | the same scripts | **18 add-ons** |
| CUSA00062 1.00 | no: no such import and no label table | no: none of the 1.06 entitlement checks (`is_lasergun_enabled`, `is_suit_paint_enabled`, ...) nor the weapons, menus, sounds or icons they unlock | none; installed DLC is kept as **Inactive** until you update to 1.06 |
| CUSA04430 1.00 (ASIA/KR) | no | no: the same as 1.00 | none; European DLC is refused, and Asian DLC would need a CUSA04430 update that no supported build has |

There is nothing for the port to switch on in 1.00 or ASIA/KR: the code that asks for an add-on and the content it
unlocks were both added by the 1.06 update, so an "installed" answer alone would unlock nothing there. Copying 1.06
scripts or data into another build is not done. Extending DLC to other builds is being investigated for a later
version; it is not part of v0.2.0.
`tests/patch_site_tests.py` checks this on each build's own executable and scripts: 1.06's label table is exactly the
catalog's add-ons, and the other builds have no import, label, entitlement check or add-on content.

### Compatibility matrix

Windows and Linux run the same installer, catalog and runtime code, and the Steam Deck runs the Linux AppImage. The
compiled DLC suites run on Windows; on Linux only the static checks on the real files ran so far, so a Linux result is
never assumed from Windows.

| Build | Region | Installation | Scenario | Installed | Recognised (launcher) | Entitlement (runtime) | Content in the game | Evidence | Windows | Linux | Manual test pending |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| CUSA00062 1.06 | EUR | base + update | no DLC | — | 0 of 18 | none | not unlocked | `aln-content-tests --empty`, startup log test | PASS | NOT RUN (compiled) | — |
| CUSA00062 1.06 | EUR | base + update | compatible add-on | yes | Installed | installed for its label | present in the scripts, checked per label | `aln-addon-install-tests`, `aln-content-tests`, `patch_site_tests.py` | PASS (headless) | static PASS; compiled NOT RUN | item in game |
| CUSA00062 1.06 | EUR | base + update | bundle, unknown label, other title or region | no, nothing written | not listed | none | — | `aln-addon-install-tests` | PASS | NOT RUN (compiled) | — |
| CUSA00062 1.06 | EUR | base + update | reinstalled | unchanged (already installed) | Installed | unchanged | — | `aln-addon-install-tests` | PASS | NOT RUN (compiled) | — |
| CUSA00062 1.06 | EUR | base + update | after restart | read again from disk | Installed | installed again at start | — | startup registration tests | PASS | NOT RUN (compiled) | item still there |
| CUSA00062 1.06 | EUR | base + update | after the official update is installed or removed, or the port updates | kept | Installed again on 1.06 | — | — | `aln-game-install-tests`, updater path tests | PASS | NOT RUN (compiled) | port update from v0.1.1 |
| CUSA00062 1.06 | EUR | complete package | compatible add-on, after restart | yes | Installed | installed for its label | the same scripts | complete-package registration tests, `patch_site_tests.py` | PASS (headless) | static PASS; compiled NOT RUN | item in game |
| CUSA00062 1.00 | EUR | base | no DLC / DLC installed under 1.06 | kept on disk | Inactive | none | none in this build | `aln-addon-install-tests`, `patch_site_tests.py` (no import, labels, natives or content) | PASS | static PASS; compiled NOT RUN | Inactive shown |
| CUSA00062 1.00 | EUR | base | updated to 1.06 afterwards | the same folders | Installed | installed | as 1.06 | build policy tests | PASS | NOT RUN (compiled) | — |
| CUSA04430 1.00 | ASIA/KR | base | European DLC | refused, install disabled | not offered | none | none in this build | `aln-addon-install-tests`, `patch_site_tests.py` | PASS | static PASS; compiled NOT RUN | refusal shown |
| CUSA04430 1.00 | ASIA/KR | base | Asian DLC | not supported | — | — | none in this build | `patch_site_tests.py` | PASS (static) | static PASS | — |

### Add-ons and bundles

- **18 add-ons:** the labels the 1.06 executable asks for. This includes **Commando Voice** (`ANCOMMSMSGPACK01`): the
  game's own label table holds it and its scripts unlock their commando voice messages with it (`is_comms_messages_enabled`).
  No package of it was available here, so only a genuine package with exactly the content ID
  `EP9000-CUSA00062_00-ANCOMMSMSGPACK01` installs.
- **3 bundles:** Conquerors Pack, Survivors Pack and the DLC Season Pass are store entitlements of their own; their
  contents are separate add-on packages, and the game never asks for a bundle's label. A bundle package is recognised
  and refused with a message saying to install the add-ons it contains; installing a bundle never unlocks its
  contents. A bundle folder installed by an earlier build is shown as **Not used** and can be removed.

### What was verified

| Level | Status |
| --- | --- |
| Installation | headless, synthetic packages: identity, region and catalog checks; truncated, damaged and mismatched packages, bundles and unknown labels refused without a change; reinstall; removal, also with a file held open; junctions and symbolic links; installed DLC kept while the official update is installed and removed |
| Entitlement | headless: the per-label answer for official 1.06 and the complete 1.06 package, none for 1.00 and ASIA/KR, exactly the rows the launcher lists as Installed |
| Recognised by the game | statically: 1.06 asks for exactly these labels and its scripts check them; not run in game |
| Gameplay | not confirmed yet, on any platform |

Windows and Linux use the same installer, runtime and catalog; Linux and the Steam Deck keep DLC in `game/addcont`
beside the AppImage, never inside it, and an AppImage update does not touch it. Installing real packages runs only with
`tools\test.ps1 -DlcPackages <folder>`.

## Unsupported or unknown DLC packages

If a readable package is not in the supported catalog, nothing is installed. The launcher displays a short notice and writes a scrubbed `ALIENATION DLC DIAGNOSTICS` block (package metadata, structure summary and catalog comparison, without personal paths) to the session log so support can be added later.
