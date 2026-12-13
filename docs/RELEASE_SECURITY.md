# Release security checks

Run these on the final artifacts, after the last package run. Repackaging changes the ZIP and AppImage hashes, and a
rebuild changes `alienation.exe` and `trg-updater.exe`, so a scan only counts for the exact file that gets published.

A clean ZIP scan does not cover the programs inside it: scan each file below on its own. Uploads stay manual.

| File | Why |
| --- | --- |
| `AlienationPC-v<version>-windows-x64.zip` | What Windows players download |
| `alienation.exe`, from `dist\AlienationPC-v<version>-windows-x64\` | The program Windows players run |
| `trg-updater.exe`, from the same folder | The helper the launcher starts to update itself |
| `AlienationPC-v<version>-x86_64.AppImage` | What Linux players download |

`tools\package.ps1` prints the ZIP, `alienation.exe` and `trg-updater.exe` hashes when it finishes; the staged
programs are the ones inside the ZIP. Check that each file you upload has the hash it printed, and that each
VirusTotal report shows that same SHA-256.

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

Record all eight values before publishing. The release notes' SHA-256 and VirusTotal tables list every file.

| File | SHA-256 | VirusTotal URL |
| --- | --- | --- |
| Windows ZIP | | |
| `alienation.exe` | | |
| `trg-updater.exe` | | |
| Linux AppImage | | |

## Before publishing

Do not publish while an engine flags any of these files, unless the detection has been investigated to a conclusion
and that conclusion is written down. A detection of a program that was not changed can be sent to the vendor as a
false positive (Microsoft: https://www.microsoft.com/wdsi/filesubmission), with the file's SHA-256.

Never work around a detection by packing, obfuscating or encrypting the program, by disabling a security product or
by asking players to add an exclusion.
