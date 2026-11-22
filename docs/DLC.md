# DLC

Install compatible Alienation add-on packages from your own legally obtained copy of the game. **No DLC files, game files or licences are included with this port.** Source `.pkg` files are only read and are never modified, renamed or deleted.

## Requirements

- Supported European game build: **CUSA00062 1.06** (installed from the official base + 1.06 update, or from a verified complete 1.06 package).
- **CUSA00062 1.00** does not activate DLC. If DLC was already installed under 1.06 and you switch back to 1.00, the files stay on disk and appear as **Inactive** in the launcher without being exposed to the game or deleted.
- Close any running game before installing DLC, then start or restart the game afterwards.
- The UPGRADES / STATUS screen of 1.06 no longer offers the Y PlayStation Store shortcut, which has nothing to open on PC. Purchased Content and its icons are unchanged.

## Using the DLC page

Open the **DLC** page (directly below **Play** in the launcher sidebar). The status card shows how many of the 19 European add-on packages are installed, and the list below shows each package's state (**Installed**, **Not installed** or **Inactive**).

- **Install DLC...**: select a single `.pkg` (or `.PKG`) add-on package to validate and install.
- **Install all from folder...**: select a folder to scan its direct `.pkg`/`.PKG` files (non-recursive) and install recognized packages sequentially. Already installed packages are skipped, unsupported or failed packages do not discard completed installs, and a completion summary reports **Installed**, **Already installed**, **Unknown** and **Failed** counts.

## Storage

Installed add-ons are stored separately from the base game, updates, settings and saves under:

```text
game/addcont/<TITLE_ID>/<ENTITLEMENT_LABEL>
```

For European Alienation, this is `game/addcont/CUSA00062/<ENTITLEMENT_LABEL>`. Each installation extracts into a temporary staging folder first and activates atomically once verified. Reinstalling an already valid DLC is a no-op, and existing incomplete or conflicting folders are preserved without being overwritten. At runtime, DLC mounts are read-only and cannot modify saves or user data.

## Unsupported or unknown DLC packages

If a readable package is not in the supported catalog, nothing is installed. The launcher displays a short notice and writes a scrubbed `ALIENATION DLC DIAGNOSTICS` block (package metadata, structure summary and catalog comparison, without personal paths) to the session log so support can be added later.
