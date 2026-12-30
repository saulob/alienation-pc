# Release and self-update

The project version is the `project(alienation_pc VERSION x.y.z)` line in `CMakeLists.txt`. The executable's version
resource, the launcher subtitle and Port version row, the updater's current version, the packagers and every artifact name
read it. Nothing is published, tagged or uploaded by these tools.

## Windows package

    pwsh -NoProfile -ExecutionPolicy Bypass -File tools\package-release.ps1               # Windows ZIP and Linux AppImage
    pwsh -NoProfile -ExecutionPolicy Bypass -File tools\package.ps1                       # Windows only
    pwsh -NoProfile -ExecutionPolicy Bypass -File tools\package.ps1 -SkipBuild            # package the existing build
    pwsh -NoProfile -ExecutionPolicy Bypass -File tools\package.ps1 -VerifyOnly dist\<name>.zip

`tools\package.ps1` builds with `tools\build.ps1 -Config Release` into `build\cmake\clang64-release` (development and
test builds stay `RelWithDebInfo`), checks the CMake cache, the actual compiler commands and that Ninja has no pending
work, then stages the allowlisted files into `dist\AlienationPC-v<version>-windows-x64\`, runs
`tools\check-release-folder.ps1` on it, writes `AlienationPC-v<version>-windows-x64.zip` and `.zip.sha256` next to it, then
extracts the ZIP into a temporary folder and checks it again.

The ZIP holds one folder, `AlienationPC-v<version>-windows-x64`, with `alienation.exe`, `trg-updater.exe`, the DLLs they
load (SDL3, the LGPL FFmpeg and the MSYS2 libraries listed in
`licenses\MSYS2-PACKAGES.txt`), `README.txt`, `LICENSE.txt`, `licenses\` and `assets\launcher\header-art.png` and
`sponsor-heart.png`. Nothing else: no game files, PS4 packages, `eboot.bin`, `user`, `user_data`, saves, profiles, logs,
caches, dumps, symbols, RenderDoc or Vulkan layers, updater workspaces or `trg-updater.log`, developer paths or
`DEBUG_SAULO` text. The checker also refuses a DLL that nothing imports, ANGLE (`libEGL.dll`, `libGLESv2.dll`: nothing in the release loads them), an `alienation.exe` whose
version differs from the folder name, and a `trg-updater.exe` that imports anything but Windows.

A `RelWithDebInfo`, stale or incomplete build is refused before anything is staged, on both platforms.
`recomplauncher.json` (Issue #15) is the one JSON file a release may hold, only at its root, next to `alienation.exe`.
From v0.2.1 every Windows ZIP and every AppImage carries it, and the checkers refuse a release whose copy is missing or
differs from the repository's `recomplauncher.json` by a single byte. See [RecompLauncher](#recomplauncher) below.

`trg-updater.exe` is built by the same MSYS2 CLANG64 CMake build as the game, linked `-static`: its only imports are
`KERNEL32`, `SHELL32` and the Windows UCRT (`api-ms-win-crt-*`), so it runs from `%TEMP%\trg-update-*` without any DLL of
the installation. Its debug information goes to `dist\AlienationPC-v<version>-windows-x64-symbols\trg-updater.debug`,
outside the ZIP.

`tools\test-release-check.ps1` (part of `tools\test.ps1`) runs the checker on placeholder folders and ZIPs that each add
one forbidden item or damage one thing.

## Linux AppImage

    tools/package-linux.sh            # in UbuntuBuild or another Ubuntu 20.04
    tools/package-linux.sh --verify squashfs-root    # an AppDir, e.g. from --appimage-extract
    tools/package-linux.sh --verify-appimage dist/<name>.AppImage    # a finished AppImage, read without starting it

`tools\package-release.ps1` runs it through `tools/package-release-linux.sh` in the shared WSL2 distribution `UbuntuBuild`
(Ubuntu 20.04, the glibc 2.31 baseline), or in the one `-WslDistro` names, and writes
`AlienationPC-v<version>-x86_64.AppImage` and `.AppImage.sha256`. It never falls back to another distribution: when the
chosen one cannot be used, the Windows package is still made and the release is reported as not prepared.

The AppImage starts with the reviewed runtime: its SHA-256 must be the one pinned in
`patches/appimage-runtime/baseline.env`, whatever cache it came from, and a manifest beside it must name the same pins but
may be missing. [LINUX.md](LINUX.md#building) has the environments, the shared caches and this contract in full.

`tools\test.ps1 -Filter UbuntuBuild` checks all of this without building, packaging or starting a distribution.

## Publishing a release

The updater accepts only the latest stable GitHub release of `saulob/alienation-pc`, tagged `v<version>` (`v` prefix
optional), with these assets next to each other:

| Asset | Content |
| --- | --- |
| `AlienationPC-v<version>-windows-x64.zip` | the package above |
| `AlienationPC-v<version>-windows-x64.zip.sha256` | `<sha256>  AlienationPC-v<version>-windows-x64.zip` |
| `AlienationPC-v<version>-x86_64.AppImage` | the Linux AppImage |
| `AlienationPC-v<version>-x86_64.AppImage.sha256` | `<sha256>  AlienationPC-v<version>-x86_64.AppImage` |

The SHA-256 is trusted from the GitHub asset digest first and from the `.sha256` asset otherwise. A release without one of
them is never installed. Drafts and prereleases are ignored. Release notes: `docs\releases\v<version>.md`.

The notes' SHA-256 and VirusTotal tables list the ZIP and the AppImage, nothing else, and say "Pending" until the final
files exist. Each VirusTotal link is the file report (`https://www.virustotal.com/gui/file/<sha256>`) of the hash in its
row; `tests\release_contract_tests.py` refuses another file, another link, a placeholder in place of a hash, and a hash that
is not the one of the package in `dist\`. The checks before publishing are in [RELEASE_SECURITY.md](RELEASE_SECURITY.md).

## RecompLauncher

RecompLauncher reads `recomplauncher.json` from inside the release files, never from the repository on GitHub: at the top
of the Windows ZIP next to the program (one top folder, `AlienationPC-v<version>-windows-x64/`, is unwrapped), and at the
AppImage root (`/recomplauncher.json`), which wins over an adjacent file. Its submit page (`recomplauncher.com/submit`)
looks inside the release's Windows asset; v0.2.0 carried the manifest only in the AppImage, which is why the page said
"Found it in your repo, not in a release yet". No separate `recomplauncher.json` release asset is read, so none is
uploaded: the four assets above are the whole release. The launcher picks each player's file from the words in its
name (`windows`, `x64`, `.AppImage`), so the asset names stay as they are.

Windows: RecompLauncher unpacks the ZIP, runs `alienation.exe --aln-prepare --game=<copy> [--update=<update PKG>]`
without a window to install the game into `recompdata`, then starts `alienation.exe --aln-skip-launcher`. Linux: it
unpacks the AppImage into a plain folder and runs the same arguments through `AppRun`. With `RECOMPLAUNCHER=1` the
built-in updater stays off and the game, settings and saves live in `RECOMPLAUNCHER_DATA`; started any other way,
nothing changes.

Updating from older releases:

| Installed | Built-in updater with the ZIP of v0.2.1 or later |
| --- | --- |
| v0.2.0 or later | installs it; `recomplauncher.json` is the one JSON file it accepts, at the release root |
| v0.1.0, v0.1.1 | refuses it with "The update archive contains a protected path: AlienationPC-v0.3.0-windows-x64/recomplauncher.json." The refusal happens while unpacking into its staging folder, so the installed game, settings and saves are untouched. These players download the ZIP once by hand and extract it over their folder (the release notes must say so); the updater they get then accepts later releases. |
| AppImage, any version | installs it; the AppImage is replaced as one file |

There is no safer layout. Those updaters refuse every `.json` file (`kProtectedExtensions`) and download only the exact
asset name `AlienationPC-v<version>-windows-x64.zip`. RecompLauncher needs the file named `recomplauncher.json` in the
Windows build it installs. A second ZIP without the manifest would match the same words and leave the launcher to guess
between two builds. `tests\recomplauncher_manifest_tests.py` reads the updaters of v0.1.0, v0.1.1 and v0.2.0 from
their tags and checks each of these rows against the release ZIP's entries.

Before publishing, refresh the schema copy (`cache\recomplauncher\recomplauncher.schema.json`, from
`https://recomplauncher.com/schema/recomplauncher.json`) and run `tools\test.ps1 -Build -Filter ALN-ISSUE15`. After
publishing, check the release again on the submit page; it should say "Found it in v<version>".

## How the launcher updates itself

1. One asynchronous check per launcher session; a failure is silent and never blocks Play. A repository with no
   published release (GitHub answers 404 for `latest`) is not an error.
2. A newer stable release shows the banner in the header: version, release notes link and UPDATE NOW. Nothing is installed
   without that click.
3. UPDATE NOW downloads the ZIP, checks its size and SHA-256, extracts it into a temporary staging folder (never over the
   installation) with the path, link and size checks, resolves the staging root (flat, or exactly one wrapper folder) and
   builds the manifest of release-owned files.
4. RESTART TO UPDATE copies the installed `trg-updater.exe` to `%TEMP%\trg-update-*`, writes the job there and quits the
   launcher. The helper waits for the launcher, backs up the release-owned files, replaces them, verifies the installed
   files, restarts `alienation.exe` with `--launcher` (the original arguments are kept; `--aln-skip-launcher` and
   `--launcher` are dropped first) and removes the backup, staging folder and job. On any failure it restores the backup
   and restarts the previous program. The helper writes `trg-updater.log` in its workspace.
5. A release older than the updater does not need to contain `trg-updater.exe`: the running build supplies the helper.

Protected, never part of the manifest and never touched: `game`, `user`, `user_data`, `user_data.migrating`, `logs`,
`cache`, `content`, `save`, `saves`, `savedata`, `settings`, `profiles`, `achievements`, `trophy`, `trophies`,
`screenshots`, `online-instances`, `sce_sys`, `sce_module`, `prepared`, `extracted`, `image`, `dlc`, the title folders
`CUSA00062` and `CUSA04430`, `alienation.ini`, `keys.json`, the last run logs and the original game's files
(`eboot.bin`, `param.sfo`, `boot.bin`, `content.bin`, `image.json`, …), and the file types `.pkg .sfo .self .sprx .prx
.elf .cpk .psarc .plt .trp .sav .dat .log .dmp .pdb .ilk .obj .bin .ini .json .key .meta .spv .part .bak .tmp .zip .7z
.rar .tar .gz .appimage`. The release carries no configuration file: the player's settings are
`user\alienation.ini`, user-owned and never replaced.

On Linux the AppImage is the whole installation. The launcher replaces the AppImage the run was started from (`APPIMAGE`,
which must be an `AlienationPC-v<version>-x86_64.AppImage` outside its own mount, with the running program inside
`APPDIR`) with a verified sibling file, keeps its permissions, and starts it again; if it cannot be started, the previous
AppImage is put back. `user` and `game` stay beside the AppImage, never inside the mount.

## Testing the banner without a public release

Always from a disposable extraction of the package, never from the development folder. The master switch makes the other
variables effective; without it they do nothing.

    $env:ALN_UPDATE_TEST = '1'
    $env:ALN_UPDATE_TEST_CURRENT_VERSION = '0.0.9'             # reported as the running version
    $env:ALN_UPDATE_TEST_RELEASE_JSON = 'C:\path\release.json'  # GitHub release JSON used instead of the network
    $env:ALN_UPDATE_TEST_ASSET_SHA256 = '<sha256 of the ZIP>'   # trusted digest for the injected release

The variables are removed from the environment of the restarted program; everything else is kept.

With no public release, the banner, the release notes link, UPDATE NOW, the verification states and the retry/error state
can be checked, but the download itself ends in a 404 from GitHub: that is expected, and a real replacement can only be
tried once the release exists. The replacement itself (backup, replace, verify, restart, rollback, development executable
replaced by a public release of the same version) is covered by `aln-update-tests` and `aln-update-helper-tests`.

### Local test, step by step

    $root = git rev-parse --show-toplevel
    Set-Location $root
    $version = (Select-String -Path CMakeLists.txt -Pattern '^project\(alienation_pc VERSION ([0-9.]+)').Matches[0].Groups[1].Value
    $name = "AlienationPC-v$version-windows-x64"

    # 1. The official package, then its checks again from the ZIP.
    .\tools\package.ps1
    .\tools\package.ps1 -VerifyOnly "dist\$name"
    .\tools\package.ps1 -VerifyOnly "dist\$name.zip"

    # 2. A disposable extraction.
    $test = Join-Path $env:TEMP 'alienation-updater-test'
    Remove-Item $test -Recurse -Force -ErrorAction SilentlyContinue
    Expand-Archive "dist\$name.zip" $test
    $exe = Join-Path $test "$name\alienation.exe"

    # 3. The release JSON for the generated ZIP.
    $zip = Get-Item "dist\$name.zip"
    $hash = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLowerInvariant()
    $url = "https://github.com/saulob/alienation-pc/releases/download/v$version/$($zip.Name)"
    $json = Join-Path $test 'release.json'
    @{ tag_name = "v$version"; draft = $false; prerelease = $false
       html_url = "https://github.com/saulob/alienation-pc/releases/tag/v$version"; body = 'Updater test'
       assets = @(@{ name = $zip.Name; size = $zip.Length; browser_download_url = $url; digest = "sha256:$hash" }) } |
        ConvertTo-Json -Depth 5 | Set-Content $json -Encoding utf8

    # 4. Test mode, then start the extracted program by hand (--launcher shows the launcher).
    Get-ChildItem Env:ALN_UPDATE_TEST* | Remove-Item
    $env:ALN_UPDATE_TEST = '1'
    $env:ALN_UPDATE_TEST_CURRENT_VERSION = '0.0.9'
    $env:ALN_UPDATE_TEST_RELEASE_JSON = $json
    $env:ALN_UPDATE_TEST_ASSET_SHA256 = $hash
    & $exe --launcher

    # 5. Afterwards.
    Get-ChildItem Env:ALN_UPDATE_TEST* | Remove-Item
    Get-ChildItem (Join-Path $env:TEMP 'trg-update-*\trg-updater.log') -ErrorAction SilentlyContinue

Check the launcher subtitle and About page (`v<version>`), the banner (Update available, Version, You are using 0.0.9,
Release notes, UPDATE NOW), and the download attempt, at 100%, 150% and 225% display scaling. Without a public release
the download ends in the 404 error state with RETRY: expected.
