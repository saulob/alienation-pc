# Review of the changes since version 0.3.0

Reviews `POST-030-FULL-CODE-REVIEW-E7B4D9`, `POST-030-FINAL-REVIEW-SECOND-PASS-B8F3E6` and `POST-030-FINAL-SAFETY-REVIEW-C9F4A7`, 2026-12-28, branch
`review/post-0.3.0-full-code-review`, from `0515b5b7` (v0.3.0) to `2d58931`: 25 commits, 394 files (204 added, 190 changed),
+84,977 / -13,211 lines.

By reading only. Nothing of the project was built, started or tested by the reviews. The first run of the tests (run_132) found one more
defect of the fixes, copies of damaged saves named after the work copy, and four mistakes in the tests. The second (run_133) passed 88 of 92
suites and 1228 of 1230 counter-proofs; the two mistakes of tests it showed were corrected, and the third (run_134)
passed all 92 suites and 1230 counter-proofs, 50 suites on Windows and 42 on Linux.
"Reviewed" means the change was read against the code around it; it is not a proof that the area has no defect.

## What was read

| Files | Count | How |
| --- | --- | --- |
| `tests/` | 156 | 125 read whole, 31 only what changed since 0.3.0 |
| `server/lobby/test/` | 25 | 17 read whole, 8 only what changed (`abuse`, `compatibility`, four of `invasion`, `metrics`, `rankings`) |
| Sources, tools, documents | 211 | what changed, read by area; no record of which were read whole |
| Generated data | 2 | by a consistency check of the whole file, its generator and what uses it, not byte by byte. `controller_prompts_data.c`: 11 arrays, every length and unpacked size equals its table row. `known_game_files.h`: 951, 22, 35 and 23 entries, sorted, no name twice, no empty size, no odd path; not compared with the prepared builds |

Not covered by reading: the contents of a finished package, which needs a release build; a comparison with upstream shadPS4, of which there is
no checkout here; most of the script values of CUSA04430, checked by structure only.

| Area | State |
| --- | --- |
| Saves of 1.00 and 1.06, save layer, several games at once | reviewed, S1 to S18 fixed |
| Integrity record, recovery of characters marked by 0.3.0 | reviewed, I1 to I6 fixed |
| Worker: rankings, leagues, recovery, missions, invasions | reviewed, W1 to W3 fixed. `bounties`, `metrics`, `incidents`, `relay`, `edge`, `admin`, `sha256` have no change since 0.3.0 |
| Online protocols 1 to 4 | reviewed, no defect |
| Script patches, layout, texts, native hooks | reviewed, T1 fixed; every edit compared with the three installed `stream.dat` by a read-only script |
| GPU: spawn loops, GDS, wave64, particle memory, write faults | reviewed, no defect proven |
| Frame pacing, step recovery, mouse, pad, F1 menu, launcher settings, window | reviewed, no defect |
| Installer, linked folders, DLC, updates | reviewed, D1 and D2 fixed |
| Build, AppImage, release scripts | reviewed, Z1 fixed. `build.ps1` has no change since 0.3.0 |
| Test runner and suites | reviewed, D3 and D4 fixed |

## Defects fixed

P0: loss of a save, corruption. P1: lost progress or a main feature broken. P2: secondary behaviour. P3: minor.
S1 to S12, S14, I3 and D2 are defects of code written after 0.3.0 and were never in a release. That version has no lock between games at all, so
there two games on one profile can always lose a save.

### Z1, P1: on some Linux systems no script patch fits

- Where: `CMakeLists.txt`, `tools/package-linux.sh`. Linux, all three builds. In 0.3.0 too.
- Cause: the AppImage took `libz.so.1` from the system. Changed scripts and texts are packed again at each start and must fit fixed
  blocks. With stock zlib 2,793 (1.00), 4,051 (CUSA04430) and 6,580 (1.06) bytes are left; with Chromium's zlib, 47 to 49 KB are missing.
- For the player: without the script patches the difficulties, leagues and fixes brought to the older builds, and the online protocol
  that goes with them, are off.
- Not measured: zlib-ng itself. That Fedora and Bazzite ship it as the system's zlib is general knowledge, not checked here.
- Fix: `libz.a` is linked in, its symbols hidden; packaging refuses a program that needs or exports libz.
- Tests: `aln-build-parity-tests` ("the program packs with a zlib of its own"), `release_inputs_tests.ps1` with altered copies.
- Residual: the size depends on the zlib of the build system; the parity suite packs with that same library.
- Only the program's own zlib is checked. A library of the system or of the AppImage may still bring the system's `libz.so.1` for itself.

### Saves

All on Windows and Linux. 1.00 and 1.06 share a save; CUSA04430 goes through the same code alone. Suites: SB is `aln-save-builds-tests`,
SP is `aln-shared-profile-tests`, whose games are processes of their own.

| Id | Class | Defect | Fix | Counter-proofs |
| --- | --- | --- | --- | --- |
| S1 | P0 | A game that read a save let go of it, so another one could change it, or share its work folder | whoever reads keeps the lock until the save is closed | SP `read-lets-go`, `view-lets-go`, `save-not-held` |
| S2 | P1 | What the port changes on opening a save counted as a change made with a cheat, for characters nobody played | compared as the running build gets them | SB `opening-counts-as-a-change` |
| S3 | P0 | A damaged `aln-characters.dat` was replaced with no copy, and with it the characters only it held | a copy first; no copy, no write | SB `damaged-characters-not-kept`, `replaced-without-a-copy` |
| S4 | P1 | Only the first damaged save was kept, and half a copy counted as one | whole copies: the first and the three latest different ones | SB `only-the-first-damage-kept`, `first-copy-goes`, `copies-without-end`, `same-damage-kept-twice`, `folder-of-the-player-goes` |
| S5 | P1 | A slot the port does not understand could be written over, or count as deleted | left as it is | SB `unknown-slot-written-over`, `unknown-slot-is-a-deletion` |
| S6 | P2 | One character too big for the save hid the ones after it | only that one waits beside the save | SB `big-character-hides-the-rest` |
| S7 | P2 | A crafted `aln-characters.dat` could name places outside the list, or levels of the wrong length | such a file counts as damaged | SB `any-place-accepted`, `levels-of-any-length`, `extra-data-accepted` |
| S8 | P2 | A read error looked like a missing file | the save is not touched | SB `unreadable-is-absent` |
| S9 | P1 | The first save of a profile was made without the lock, so two games could each start one | the folder is made first, then locked | SP `first-save-not-held` |
| S10 | P2 | A save could be deleted while another game wrote it, and came back | a deletion waits its turn | SP `deleted-while-used` |
| S11 | P2 | The lock was given back before the characters of the save were marked | given back after | SP `let-go-before-the-marks` |
| S12 | P2 | The copy kept for another build was removed before the new one was in place | the earlier one stays until then, and comes back after an interruption | SP `kept-copy-removed-first`, with the copy, the rename and the removal failing; `old-copies-removed-first` for the copies of a damaged history |
| S13 | P1 | A folder that takes no lock was written as if nobody else could | it is only read: writing, creating and deleting are refused, and the log says why | SP `written-without-a-lock` |
| S14 | P2 | A save reached by two paths, one of them a link, had two locks | the link is followed and there is one lock | SP `link-not-followed` |
| S15 | P1 | Version 0.3.0, which takes no lock, could write into this version's work copy, and what it saved meanwhile was written over | the work copy has a name 0.3.0 does not touch; what the other program saved is kept as `<save>.other-game-1..4.aln-kept`, and without that copy nothing is written over it | SP `other-writer-lost`, `other-writer-written-over` |
| S16 | P2 | The game could end on one thread while another was saving, before the save was in place or its characters marked | the end waits up to three seconds for them | SP `end-does-not-wait` |
| S17 | P1 | Windows: a virus scanner or a backup that had a file of the finished copy open for a moment stopped its folder from moving, and the finished save was thrown away. Made after 0.3.0 | half a second of tries, then the save is copied to its place; the same wait before a save that cannot be read for a moment, or a character file that cannot be replaced, counts as failed | SP `blocked-move-loses-save`; `aln-savedata-tests` with a file held open on Windows |
| S18 | P3 | A save that could not be deleted was reported to the game as deleted. In 0.3.0 too | the same tries, then the game gets an error and nothing else of the save goes | SP `failed-deletion-is-done`; `aln-savedata-tests` on Windows |

The fourth damage of a kind, left without a copy after the first review, now gets one: past four copies the oldest but the first makes
room, and only once the new one is there.

### Integrity record

| Id | Class | Defect | Fix | Counter-proofs |
| --- | --- | --- | --- | --- |
| I1 | P2 | The record was renamed into place without a flush, unlike a save. Reasoned, not reproduced: a power loss can leave it empty, and an empty record is never written again. In 0.3.0 too | the game flushes it first; a step that fails leaves the old one | SP `failed-write-ignored`, `failed-flush-ignored`, `failed-replace-ignored`; the power loss itself cannot be tested |
| I2 (was H1) | P2 | Two games of one profile wrote over each other's record: a mark or a recovery could be lost. In 0.3.0 too | the games take turns, each on what the last one left | SP `record-not-held`, `stale-record-written`, `recovery-not-taken-in`, `old-record-wins`, `written-without-a-turn` |
| I3 | P2 | A history of causes that is damaged or of a newer version was written over | a copy of a damaged one is kept; a newer one is left alone | SP `damaged-history-written-over`, `newer-history-written-over`, `newer-record-written-over` |

| I4 | P2 | A mark made while another game held the record for more than a second stayed in memory: the game's end lost it, and until then the other game called the character verified | it goes at once to a file of its own, `unx_integrity_pending-<16 digits>.json`; every game reads those, and the next one with a turn writes the record and only then removes them | SP `pending-mark-not-written`, `nothing-read-without-a-turn`, `pending-mark-removed-unwritten`, `damaged-pending-mark-removed`, `no-last-try`, `record-written-without-a-lock` |
| I5 | P2 | A save that was finished but could not take its place yet was not looked at for marks | it is read where it waits | SP `waiting-save-not-told`, `aln-cheat-integrity-tests` |
| I6 | P2 | With a cheat used in this game, characters another game of the profile had played honestly were marked at the next mount, for good: every change since the last save was taken for this game's. In 0.3.0 too | the next mount marks only when nobody could read what the cheating game saved | SP `other-game-marked`, `aln-unx-tests` |

Only a mark with a cause waits in such a file, so an old mark of 0.3.0 never comes back after a recovery.

| The game ends | What is certain |
| --- | --- |
| Normally | saves and marks being written are waited for, three seconds at most, then one more try at the record |
| Killed | everything up to the last finished save. Between the save taking its place and its mark there are milliseconds in which a kill loses the mark |
| Power loss | the same; files are flushed before they take their place, which no test here can show |
| Killed, with a full or read-only disk | the mark is lost: there is no place to write it |

### Worker

These need a deploy of the Worker.

| Id | Class | Defect | Fix | Counter-proofs in `worker_final.test.js` |
| --- | --- | --- | --- | --- |
| W1 | P2 | The hidden score of an unverified character kept a lower, verified one of the same account off the board, or replaced it. In 0.3.0's Worker too | a hidden score neither replaces nor blocks a visible one | `unverified-best-blocks`, `unverified-replaces-the-verified` |
| W2 | P3 | With `includeUnverified` on, the country totals did not follow a recovery that hides missions. Production does not use that setting | such a login makes them be counted again; an ordinary login still does not | `recovery-unseen-by-the-totals`, `every-login-forgets-the-totals` |
| W3 | P3 | Joining a league for a stored mission was several writes without a transaction. In 0.3.0's Worker too | one transaction | `half-a-league-joined` |

### Others

| Id | Class | Defect | Fix | Test, counter-proofs |
| --- | --- | --- | --- | --- |
| T1 | P3 | One language block that does not fit dropped the new texts of every language | each of the 18 languages is changed whole or left as released, and the log names the ones left. "Create Squad" is offered only with its words in every language | `aln-text-languages-tests`, 11 |
| D1 | P3 | A broken link above the game folder was reported as an ordinary link (left open by PR #32) | named, with what to do | `aln-issue27-game-install-tests`, 3 |
| D2 | P3 | An update kept because of foreign files told the player to close programs | its own message | `aln-issue27-game-install-tests`: `foreign-update-removed`, `foreign-update-called-in-use` |
| D3 | P3 | `test.ps1` accepted a suite that reports no checks | such a suite fails. The suites without a count now count what they check | `validation_tests.ps1`, `gate_tests.ps1` |
| D4 | P3 | Tests that could not notice their own subject: proofs compared with an empty baseline in three step recovery suites, controller prompt patches never inflated, and one integrity proof that the new turns would have hidden | corrected | the suites themselves |

## Hypotheses of the first review

- H1, two games and the integrity record: confirmed, fixed as I2.
- H2, `dispatch_args_mirror.h`, indirect arguments written a single time before their first dispatch are not mirrored: discarded as a defect
  of this game. The class does behave so, but the game writes the arguments in every frame, and from the second one they are mirrored. The
  simulation with the production code and the game's own shaders, effects started once included, gives what the console gives.
  `aln-issue25-particle-lifetime-tests` and `aln-particle-effects-common-tests` are in the filter for that. Not changed.
- H3, a GDS counter near 2^31 with an invalid bound: rejected. The counter can wrap, as in the original, but every loop still ends;
  `aln-particle-loop-hardening-tests` covers it.

## Limits of the original game or by decision

- Clients of 0.3.0 with several characters can be asked to sign in again after a reconnection.
- A new client with the old Worker still has missions above 10 million XP refused: deploy the Worker first.
- An older Worker put back after a deploy treats recovered characters as modified.
- `unx_runs` is never pruned. No slow query was found for 400,000 missions.
- If the scripts do not fit after the layout was served, the screen with three difficulties keeps the boxes of six. Cosmetic.
- A game of version 0.3.0 on the same profile knows no lock, and a released program cannot be taught one. What it saves while this version
  has the save open is kept. What this version saved while 0.3.0 had it open is still written over by 0.3.0, and opening a save here can make
  0.3.0's own save in progress fail, which it reports. The causes of marks stay in the history. Do not run both at once.
- In a folder that takes no lock, progress cannot be saved. That is on purpose: two games would write over each other.

## Builds and platforms

By reading, and by the suites of run_134 on both platforms. No one has played with the fixes.

| | CUSA00062 1.00 | CUSA00062 1.06 | CUSA04430 1.00 |
| --- | --- | --- | --- |
| Saves, integrity (S, I) | Windows, Linux | Windows, Linux | Windows, Linux |
| zlib (Z1) | Linux; Windows links it already | the same | the same |
| Texts (T1) | Windows, Linux | Windows, Linux (the Portuguese texts only) | Windows, Linux |
| Worker (W) | all | all | all |
| Installer (D1, D2) | Windows, Linux | Windows, Linux | Windows, Linux |

1.06 is never required. Android is not a platform of this port. What the older builds got from 1.06 and what still differs is in
[BUILD_PARITY.md](BUILD_PARITY.md).

## `alienation_341.log`

A session of about 55 seconds with an empty pipeline cache: 54.9 FPS and 93.2% game speed on average, 222 steps dropped, 200 of them in the
first 22 seconds. Its three incidents (305, 607 and 173 ms) are loading and first-time pipeline compilation; play then holds 60 FPS.
"Heap 2 over its budget" is the small heap the CPU also sees, not a lack of video memory. No defect.

## Tests

`.\tools\test.ps1 -Filter Post030Review -Jobs 4` runs 48 suites with 642 counter-proofs on Windows and 42 with 654 on Linux. Windows
alone has the crash guard, the log and five script suites (the runner, the packaging contract, the Linux build environment); Linux alone has the
handler of a crash. Every compiled suite and Worker suite changed by these reviews is in it. `tests/feature_parity_tests.py` is not: the registry
has no Python suites, so it runs with the whole of `test.ps1`.
