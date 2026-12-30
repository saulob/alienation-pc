# Release security checks

Run these on the final artifacts, after the last package run. Repackaging changes the ZIP and AppImage hashes, so a
result only counts for the exact file that gets published.

## VirusTotal

Only the two files players download are submitted and listed. Uploads stay manual; no script uploads anything.

| File | Why |
| --- | --- |
| `AlienationPC-v<version>-windows-x64.zip` | What Windows players download |
| `AlienationPC-v<version>-x86_64.AppImage` | What Linux players download |

Check that each file you upload has the SHA-256 in its `.sha256` file, and that its VirusTotal report shows that same
SHA-256. The release notes list these two files, their hashes and their reports. A file without a result says "Pending",
and a detection is written down as it is.

## Local checks

The programs inside the packages are checked here, not on VirusTotal:

| Package | Command | What it refuses |
| --- | --- | --- |
| Windows ZIP | `tools\package.ps1 -VerifyOnly dist\<name>.zip` | a file outside the list, `alienation.exe` or `trg-updater.exe` without its protections or with debug data, an unknown DLL, a secret, a local path, a wrong `.sha256` |
| Linux AppImage | `tools/package-linux.sh --verify-appimage dist/<name>.AppImage` | a file outside the list, a runtime other than the pinned one, a library without a recorded origin or that nothing provides, unsafe permissions or links, a secret, a local path, a wrong `.sha256` |

Each packager applies its rules before it writes a package. The AppImage command only reads the file, with
`unsquashfs`; neither the runtime nor the program is started. `tools\package.ps1` prints the hashes of the ZIP,
`alienation.exe` and `trg-updater.exe`, so an installed program can be compared with the package it came from.

## How the programs are built

- Compiled with `-O2 -g -DNDEBUG`, the level the tests and the manual play run at. `CMakeLists.txt` sets it for
  Release, the gates refuse any other level, and the debug paths are fixed (`-fdebug-prefix-map`), so any checkout and
  build folder gives the same programs and the same symbols.
- `alienation.exe` is linked with ThinLTO (`-flto=thin`, the LTO backend at `--lto-O2`, the same level as the compile) across the program
  and the project libraries it links, in the Windows Release configuration only. The development build and every
  test binary stay non-LTO. This is the layout change that took the 0.2.2 program past VirusTotal's Trapmine ML
  verdict (see the Odin Sphere port, which did the same). The first 0.3.0 candidate left the new UNX library and the
  small project libraries out and was flagged again; the release contract now requires every project library linked
  into the program in the LTO list. `trg-updater.exe` is not LTO.
- Linked with `--no-insert-timestamp`: the PE header carries no link time, so the same inputs link to the same bytes.
- Staged with `llvm-objcopy --strip-all`: no debug information and no COFF symbol table in the released programs.
  The debug information (DWARF and symbols) stays in `dist\AlienationPC-v<version>-windows-x64-symbols\`, outside the
  ZIP, for crash dump analysis; the folder belongs to that version. `trg-updater.exe` keeps a debug link to
  `trg-updater.debug`. `alienation.exe` has no debug link: its section name would need a COFF string table after the
  last section. It keeps only the build id the linker writes (the `.buildid` section and its CodeView debug directory),
  with no debug section, no COFF string table and no data after its last section. `tools\package.ps1` refuses a staged
  program that still has a time stamp or symbols, and an `alienation.exe` with a debug link, a debug section or
  trailing data; `tools\check-release-folder.ps1` checks it again in the ZIP.
- No packer, no obfuscation, no encryption of code; ASLR (`DYNAMIC_BASE`) and DEP (`NX_COMPAT`) stay on. High-entropy
  ASLR is off for `alienation.exe` only, because the PS4 address range the game runs in must stay free.
- Every Windows compile command uses `-fstack-protector-strong`; the Release gate refuses a build without it. The
  release check refuses a program without ASLR or DEP, with a console subsystem, with a section both writable and
  executable, an `alienation.exe` whose manifest does not declare `asInvoker`, or a `trg-updater.exe` without
  high-entropy ASLR.
- At run time no host code is writable and executable at once: the shader resource table walkers the GPU code
  generates are written through a read-write view and run from a read-execute view of the same pages.
  `alienation.exe` takes the current directory out of the DLL search path; `trg-updater.exe` loads later DLLs from
  System32 only.
- Guest memory keeps the protections the PS4 game asks for, writable and executable together only when it asks.
  Its views are mapped with that maximum so a later protection change of the game can still be honoured.

## Release report

Record these values before publishing, here or in the release notes.

| File | SHA-256 | VirusTotal URL |
| --- | --- | --- |
| Windows ZIP | | |
| Linux AppImage | | |

## Before publishing

Do not publish while an engine flags either file, unless the detection has been investigated to a conclusion and that
conclusion is written down. Compare the package with the last clean release: runtime, file list, libraries and their
origin, permissions, and what the program imports. A detection is not a false positive because other engines disagree.

Never work around a detection by packing, obfuscating or encrypting the program, by disabling a security product or
by asking players to add an exclusion.

## v0.4.0 AppImage record

This record is about an AppImage built before publication and replaced afterwards. The published packages are others, both
passed the VirusTotal verification of the project owner, and the result below does not describe them:

| Published file | SHA-256 |
| --- | --- |
| `AlienationPC-v0.4.0-windows-x64.zip` | `fc5412e3e6e5acae2a6617a09bd0ec9ff40f14632e38f2711a15348cbe52bad6` |
| `AlienationPC-v0.4.0-x86_64.AppImage` | `7e667e0f83fe481892241b37371743470acd050a7d8a8db290eafc2ca54ac5a2` |

VirusTotal of the replaced AppImage, SHA-256 `21bbc78c95e5e7bf96fc99fc971cb80b209b5ee538ec22be88bfcd7c674afc29`: 1 of 64 engines, Microsoft, `Trojan:Script/Wacatac.B!ml`.

What a comparison with the AppImage of v0.3.0 shows, read without starting either file:

- The runtime is the pinned one in both; only the digest `appimagetool` writes into it differs.
- The AppImage holds exactly the staged files, and only zero padding follows its file system. The only added file is the licence text
  of zlib.
- 15 of the 16 bundled libraries are the same bytes. `libcrypto.so.3` is the same OpenSSL 3.5.9 built again: its code is
  identical, and only the build date and build id differ.
- zlib is now part of the program (Ubuntu's `libz.a`, 1.2.11.dfsg-2ubuntu1.5) instead of the system's `libz.so.1`.
- The program is the output of the release build, from sources equal to the repository's. It imports no function to start
  programs, use the network or delete files that v0.3.0 did not import.
- No secret, local path, game file or undeclared program was found.

Two parts of the package delete files of their own: the runtime removes the private folder it unpacks into when FUSE is not
available, and the updater removes its download folder and the backup of the AppImage it replaced. Both are needed, and
v0.3.0 has them too.

No sign of tampering was found. What the engine reacts to is not known, so this is not recorded as a confirmed false
positive.
