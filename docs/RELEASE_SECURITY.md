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

- Linked with `--no-insert-timestamp`: the PE header carries no link time, so the same inputs link to the same bytes.
- Staged with `llvm-objcopy --strip-all`: no debug information and no COFF symbol table in the released programs.
  The debug information stays in `dist\AlienationPC-v<version>-windows-x64-symbols\`, outside the ZIP, linked by
  name for crash dump analysis. `tools\package.ps1` refuses a staged program that still has a time stamp or symbols.
- No packer, no obfuscation, no encryption of code; ASLR (`DYNAMIC_BASE`) and DEP (`NX_COMPAT`) stay on. High-entropy
  ASLR is off for `alienation.exe` only, because the PS4 address range the game runs in must stay free.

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
