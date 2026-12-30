# Parity audit of v0.4.0

Everything that changed since v0.3.0 (`0515b5b7`), on six targets: CUSA00062 1.00 (EUR 1.00), CUSA00062 1.06 (EUR 1.06) and CUSA04430 1.00
(KR), each on Windows and Linux. The audit covers the 28 commits up to `db662dc` and the files not committed yet. It was done by reading the code, the
original scripts, data and executables of the three builds, and the reports of earlier test runs. **Nothing was built, run or played for it.**
The states in the matrix are those before run_143; what ran since is under [Tests](#tests).

Related pages: [Build parity](BUILD_PARITY.md), [Game builds](GAME_BUILDS.md), [Review after v0.3.0](POST_030_REVIEW.md).

## Result

- 175 changes are listed below, each with its state on the six targets: the 161 of the first pass and the 14 added by it and after it
  (SCR-65 to SCR-72, SAV-16 to SAV-19, INS-09, ONL-11).
- No change is known that one platform needs and only the other has. No change is partial or missing on a target where it applies.
- What stays different between builds is listed under [Limits](#limits).
- The balance tables, which no earlier pass had compared, were not those of 1.06 in the older builds (F-13). They are now.
- The comparison of the scripts is complete: the last 899 pieces were read and none is unknown, see [What was read last](#what-was-read-last).

| Validation of the 175 changes, each counted once by its weakest target | Changes | Of the first 161 |
|---|---|---|
| Automated test passed before, and neither the change's file nor the suite's source was edited since | 56 | 56 |
| Automated test passed before, but the file or the suite is among the edits not committed yet | 94 | 94 |
| Test written or changed, not run | 23 | 9 |
| Read only, on at least one target | 2 | 2 |
| Without coverage | 0 | 0 |

## Defects found and fixed

| | Defect | Targets | Fix | Test |
|---|---|---|---|---|
| F-01 | Where Gamescope never reports the focus, mouse aiming worked and the crosshair stayed hidden | the three builds on Linux | `gpu/shim/window.cpp` `UpdateCursor` takes such a session as focused, as the input code did | `aln-mouse-input-tests`, copy `cursor-waits-for-the-focus` |
| F-02 | The place of the aim was still asked for in the scripts when the interpreter hook could not be installed; the instruction then has no handler | all six | `launcher/exit_game_stream.h` `aln_script_traps_wanted`, used by `src/loader.c` | `aln-build-parity-tests`, copy `aim-trap-without-the-hook` |
| F-03 | A game that starts itself again through `sceSystemServiceLoadExec` did not wait for a save in progress (S16). No use of it by the game is known | all six | `src/runtime_services.c` `load_exec` | `aln-load-exec-tests`, 7 copies, among them `exit-does-not-wait` and `exit-waits-too-late` |
| F-04 | After an installation failed, the detailed log reached the launcher but not a game started as a process of its own | the three builds on Windows | `launcher/game_process.cpp`, `src/loader.c`, argument `--aln-detailed-log` | `aln-launcher-startup-tests` |
| F-05 | A toxic pool spared a player who stood 0.3 to 0.6 below it. 1.06 hurts from 0.6 below to 0.3 above, the older builds only 0.3 either way | EUR 1.00 and KR, both platforms | `launcher/build_parity_script.c`, "toxic pool hurts below it as in 1.06" | `aln-build-parity-behaviour-tests`, beside the code of 1.06, with changed copies |
| F-06 | The shader tests looked for the shaders of EUR 1.00 by the hashes of 1.06. The code is the same, the hashes are not, so they ran few or none | tests of EUR 1.00 | shaders are found by their code; every spawner only one or two builds have must end too | `aln-issue26-shader-tests`, `aln-bugreports01-shader-tests`, `aln-spawn-loop-bound-tests` |
| F-07 | A run could pass when a suite had read only some of the builds | tests of all targets | suites name the builds they need (`builds`), and a build that was not read fails the suite | `tests/validation_tests.ps1`, `tests/issue_selection_tests.ps1` |
| F-08 | On Linux a skipped build was not listed in the summary | tests on Linux | `tools/build.sh` | `tests/issue_selection_tests.ps1` |
| F-09 | The recoil of a player's weapon was not seen by the others; 1.06 passes a count of shots between the games | EUR 1.00 and KR, both platforms | `build_parity_script.c`, "recoil seen by others 1" to "5" | `aln-build-parity-behaviour-tests` |
| F-10 | The second level of the Ark Ship gave the rewards of the first; 1.06 gives it rewards of its own | EUR 1.00 and KR, both platforms | `build_parity_script.c`, the Ark Ship reward entries | `aln-six-difficulties-tests` |
| F-11 | Saves and game folders in Windows paths near or past 260 characters could fail: the name of a save lock adds about 35 | the three builds on Windows | `src/long_path.h`, `launcher/paths.cpp`, `src/loader.c` | `aln-shared-profile-tests` with changed copies, `aln-paths-tests` (259, 260, 261) |
| F-12 | A drive or file system that refuses to flush made a save fail, although nothing was wrong with it | all six | `src/disk_sync.h`: "not supported" counts as done, a disk error still fails | `aln-shared-profile-tests` |

| F-13 | Health, damage, XP and timing of enemies and hazards were not those of 1.06. Hazards gained 25% health a level without an end, a toxic pool of EUR 1.00 did 160 damage a second instead of 8, its Sniper 45 instead of 27, and enemies above level 30 gave other XP | EUR 1.00 and KR, both platforms | `launcher/balance_tables.cpp`: the build's own tables with the curves of 1.06, in memory | `aln-balance-parity-tests`, every number at levels 0 to 100 beside 1.06 |
| F-14 | **Made by the port in this version:** the Arch Vile of EUR 1.00 had the longer attack of 1.06 with its old damage a second, so a whole attack did about 112 instead of 69 | EUR 1.00, both platforms | `build_parity_script.c` "Arch Vile spreads its damage over attack_time", with its damage in the table | `aln-balance-parity-tests`, copy `damage-not-spread` |
| F-15 | A battleship had no room with a reward; 1.06 gives each one | EUR 1.00 and KR, both platforms | `launcher/balance_tables.cpp`, two numbers of the room list | `aln-balance-parity-tests`, copies `battleship-without-a-reward`, `reward-in-another-ship` |
| F-16 | The three added difficulties gave gear as rare as the third one. The game takes the last row of a table that has only three | EUR 1.00 and KR, both platforms | `src/loot_rarity.c`, at the game's own choice of a rarity; the larger table does not fit its block | `aln-balance-parity-tests`, the game's own function of each boot image beside that of 1.06 |
| F-17 | A drive that turned read-only while the save folder was flushed counted as done | the three builds on Linux | `src/runtime_savedata.c` `sync_dir` | `aln-shared-profile-tests` |
| F-18 | A toxic pool that never ends went on working however far the players were, and its effect was switched on by another distance. In 1.06 it sleeps from 40 away and shows within 30 | EUR 1.00 and KR, both platforms | `build_parity_script.c` "a toxic pool far from the players sleeps", "a toxic pool shows its effect within 30" | `aln-build-parity-behaviour-tests`, beside the code of 1.06, 3 copies |
| F-19 | Where a mission replaces enemies by others, EUR 1.00 put in a weak soldier and a Sniper that KR and 1.06 had replaced by a flame soldier and a strong one | EUR 1.00, both platforms | `launcher/balance_tables.cpp` `WithLaterSoldiers` | `aln-balance-parity-tests`, copy `soldiers-of-the-older-build` |
| F-20 | A system call that is interrupted each time was made again without an end, so a save could hang. A folder whose flush was interrupted, or made on a closed file, counted as done | the three builds on Linux | `src/interrupted.h`: 100 in a row, then a failure; `runtime_savedata.c` `sync_dir` also names a folder the disk does not confirm | `aln-shared-profile-tests`, 4 copies; `aln-update-network-tests` |
| F-21 | If the scripts went in and the balance tables then did not, the game ran with a mix of both and announced a protocol for neither | EUR 1.00 and KR, both platforms | `aln_balance_follow` in `launcher/balance_tables.cpp`: such a start is refused with the reason by `src/loader.c`, before the lobby starts | `aln-balance-parity-tests`, copy `scripts-without-their-numbers` |

F-05, F-09, F-13 to F-15, F-18 and F-19 belong to the official fixes, so online protocols 2 and 3 now include them. Neither protocol was in a release before v0.4.0. A test
build of v0.4.0 made before these fixes must not play with one made after them.

## How to read the matrix

| | |
|---|---|
| P t | implemented by the port; a suite for this change passed on this platform in the run named under Evidence, and neither the change's file nor the suite's source is among the uncommitted edits. Commits made after that run were not compared |
| P o | implemented by the port; that pass is out of date, because the file or the suite was edited since |
| P w | implemented by the port; its test is written and has not run |
| P a | implemented by the port; checked by reading only |
| N a | the build has it from its makers; checked by reading only |
| - | does not apply; the reason is in the row or here: 1.06 needs no difficulty protocol, KR has its own save folder and no DLC, the AppImage and its tools are Linux only, long path names are a Windows limit |

No row is partial, missing or blocked. What is blocked or unknown is under [Limits](#limits) and has no row. "W run_136" is the Windows half of the
report in `build/logs/validation/run_136`, "L" the Linux half. No state means that the game was played.

## Matrix

### GPU, shaders and particles

| ID | Commit | Change | File and function | EUR 1.00 Win | EUR 1.00 Linux | EUR 1.06 Win | EUR 1.06 Linux | KR Win | KR Linux | Evidence | Test | Open |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| GPU-01 | 79f1f58 #26 | Particle loops that append under a condition end | `gpu/.../passes/spawn_loop_bound.cpp` `BoundSpawnAppendLoops` | P w | P w | P o | P o | P o | P o | W run_136 L run_059 | issue26-shader | the test looked for EUR 1.00 shaders by hash and found none; corrected (F-06), not run |
| GPU-02 | 79f1f58 #26 | A wave finishes an append before the count is read | `gpu/.../passes/spawn_loop_bound.cpp` `OrderWaveAppends` | P w | P w | P o | P o | P o | P o | W run_136 L run_059 | issue26-shader | as above |
| GPU-03 | 79f1f58 | Guest reads wait for a pending GPU write | `pending_guest_reads.h` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | particle-effects-common |  |
| GPU-04 | 340830b #25 | The count of a dispatch goes back to the guest | `dispatch_args_mirror.h` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | issue25-particle-lifetime |  |
| GPU-05 | 340830b #11 #23 | GPU writes noted before constants are copied | `pending_gpu_writes.h` | P t | P t | P t | P t | P t | P t | W run_136 L run_036 | issue11-pickup-residue, issue23-transient-lighting |  |
| GPU-06 | 448e91d #13 | CPU readback starts ahead of the fault | `readback_ahead.h` | P t | P t | P t | P t | P t | P t | W run_136 L run_061 | issue13-readback |  |
| GPU-07 | 448e91d #13 | Small guest writes wait for the GPU copy | `deferred_guest_writes.h` | P t | P t | P t | P t | P t | P t | W run_136 L run_061 | issue13-memory-coherence |  |
| GPU-08 | 448e91d | GPU memory ranges are kept whole (`RangeSet`) | `range_set.h` | P t | P t | P t | P t | P t | P t | W run_136 L run_061 | issue13-memory-coherence |  |
| GPU-09 | d097e4f | Loops with several pools, nested, or decided by their index end | `gpu/.../passes/spawn_loop_bound.cpp` | P w | P w | P o | P o | P o | P o | W run_136 L run_059 | bugreports01-shader | as GPU-01 |
| GPU-10 | 1731429 | The loop along a particle's path ends (0x8c0c9537, 0x6b17daf4) | `gpu/.../passes/spawn_loop_bound.cpp` | P o | P o | P o | P o | P o | P o | W run_136 L run_059 | bugreports01-shader |  |
| GPU-11 | 49debc7 | The last four known loops end (revision 7) | `gpu/.../passes/spawn_loop_bound.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_059 | particle-loop-hardening |  |
| GPU-12 | 49debc7 | Spawners whose code only some builds have: 16 in EUR 1.00, 18 in 1.06, 16 in KR | `gpu/.../passes/spawn_loop_bound.cpp` | P w | P w | P w | P w | P w | P w | W run_136 L run_059 | bugreports01-shader | the pass goes by structure, no test ran on them; new test `TestOwnSpawners`, not run |
| GPU-13 | bdb7450 | Lane masks nobody reads cost no barrier | `mask_observers.cpp`, `lower_wave64_pass.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | wave64-ballot |  |
| GPU-14 | bdb7450 | Shaders cached by earlier revisions are refused | `vk_wave64_meta.h`, `pipeline_cache_policy.h` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | wave64-ballot, particle-loop-hardening |  |
| GPU-15 | d0eebf2 | Stale surface data no longer drops a dispatch | `metadata_dispatch.h` | P t | P t | P t | P t | P t | P t | W run_136 L run_036 | bugreports02-effects |  |
| GPU-16 | d097e4f | GPU waits in slices of 100 ms | `vk_semaphore.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_054 | bugreports01-trace |  |
| GPU-17 | 79f1f58 d097e4f | Device lost report names shaders, masks and dispatches | `gpu_trace.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_055 | bugreports01-trace, issue26-trace |  |
| GPU-18 | 1e45b3a PR #30 | Each particle counter has a page of its own | `src/effect_counts.cpp` `effect_counts_install` | P t | P t | P t | P t | P t | P t | W run_136 L run_106 | effect-counts, pr30-particle-memory |  |
| GPU-19 | 1e45b3a PR #30 | A counter is zeroed without a wait | same, zero hook | P t | P t | P t | P t | P t | P t | W run_136 L run_106 | effect-counts |  |
| GPU-20 | 1e45b3a PR #30 | A new buffer is filled without a wait | same, fill hook | P t | P t | P t | P t | P t | P t | W run_136 L run_106 | effect-counts, pr30-particle-memory |  |
| GPU-21 | 1e45b3a PR #30 | A new buffer is cleared without a wait | same, clear hook | P t | P t | P t | P t | P t | P t | W run_136 L run_106 | effect-counts, pr30-particle-memory |  |
| GPU-22 | 2390246 PR #28 | Builds with clang and libc++ 23 | `gpu/` | P t | P a | P t | P a | P t | P a | W run_136 | shader-translate | only the toolchains of the project were ever used |

### Timing and presentation

| ID | Commit | Change | File and function | EUR 1.00 Win | EUR 1.00 Linux | EUR 1.06 Win | EUR 1.06 Linux | KR Win | KR Linux | Evidence | Test | Open |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| TIM-01 | d6a3765 #5 | The submit wait is no whole vblank | `vk_presenter.cpp`, `gnmdriver.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_038 | issue5-frame-pacing |  |
| TIM-02 | d6a3765 43745e6 | Three flip slots | `aln_flip_slots.h` | P t | P t | P t | P t | P t | P t | W run_136 L run_038 | issue5-frame-pacing, present |  |
| TIM-03 | 43745e6 | A slow display does not hold the game back | `aln_present.h`, `driver.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_038 | bugreports03-performance, present |  |
| TIM-04 | 43745e6 | A late frame takes the place of a repeat | `aln_present.h` `LateFrame` | P t | P t | P t | P t | P t | P t | W run_136 L run_038 | present |  |
| TIM-05 | 43745e6 | The frame let go first is used first | `vk_presenter.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_038 | present |  |
| TIM-06 | 484ecc8 | Up to three extra steps instead of slow motion | `src/step_recovery.c`, `src/stepper_diag.c` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | bugreports06-stepper, bugreports06-simulation |  |
| TIM-07 | 484ecc8 | 30 FPS (Original) in menus and loading too | `launcher/frame_rate.c` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | bugreports06-menu, bugreports06-original |  |
| TIM-08 | 484ecc8 | Steps that are cut off are logged | `src/step_recovery.c` | P t | P t | P t | P t | P t | P t | W run_136 L run_106 | bugreports06-stepper, stepper-diag |  |
| TIM-09 | d6a3765 43745e6 484ecc8 | Pacing and frame limit lines | `aln_pacing_stats.h`, `aln_frame_limit.h` | P t | P t | P t | P t | P t | P t | W run_136 L run_106 | frame-pacing |  |

### Mouse and controls

| ID | Commit | Change | File and function | EUR 1.00 Win | EUR 1.00 Linux | EUR 1.06 Win | EUR 1.06 Linux | KR Win | KR Linux | Evidence | Test | Open |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| INP-01 | 523da9e PR #29 | Mouse aims for player 1 | `gpu/shim/aln_mouse_aim.h` | P t | P t | P t | P t | P t | P t | W run_136 L run_067 | mouse-aim |  |
| INP-02 | c40bd2f PR #29 | Aim from the character's place on screen | `src/aim_camera.cpp` `aim_camera_install` | P o | P o | P o | P o | P o | P o | W run_136 L run_067 | aim-camera |  |
| INP-03 | 9b2852d | The place comes from the player script | `src/script_hook.cpp` `ObserveAim` | P t | P t | P t | P t | P t | P t | W run_136 L run_067 | mouse-session |  |
| INP-04 | 9b2852d | Respawn, seat change and late join keep the right player | `src/aim_player.h` `NotePlayer` | P t | P t | P t | P t | P t | P t | W run_136 L run_067 | mouse-session |  |
| INP-05 | 9b2852d | No script asks for the interpreter hook without it | `exit_game_stream.h` `aln_script_traps_wanted`, `loader.c` | P w | P w | P w | P w | P w | P w | W run_136 L run_134 | build-parity | fixed by this audit (F-02), not run |
| INP-06 | 9b2852d | Buttons, side buttons and wheel, with binds | `aln_mouse_input.h`, `aln_mouse_binds.h` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | mouse-input, mouse-launcher |  |
| INP-07 | 9b2852d | Left button shoots (R2), right one hits (R1) | `aln_mouse_binds.h` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | mouse-input |  |
| INP-08 | 9b2852d | F1, dialogs and lost focus take the mouse away | `gpu/shim/window.cpp` `MouseBlocked` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | mouse-input |  |
| INP-09 | 9b2852d | Crosshair in play, also where Gamescope reports no focus | `gpu/shim/window.cpp` `UpdateCursor` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | mouse-input | the Gamescope part was fixed by this audit (F-01), not run |
| INP-10 | 9b2852d | Mouse and right stick take the aim from each other | `aln_mouse_aim.h`, `runtime_pad.c` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | mouse-input, mouse-aim |  |
| INP-11 | 9b2852d | Mouse section of the launcher | `launcher.cpp` `MouseRows` | P o | P o | P o | P o | P o | P o | W run_136 L run_067 | mouse-launcher |  |
| INP-12 | 9b2852d | Mouse rows of F1 | `aln_options_menu.h` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | mouse-input |  |
| INP-13 | 9b2852d | Xbox class pictures name the right action | `controller_prompts_data.c` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | controller-prompts |  |

### Script changes: leagues, fixes, difficulties, status, squads

| ID | Commit | Change | File and function | EUR 1.00 Win | EUR 1.00 Linux | EUR 1.06 Win | EUR 1.06 Linux | KR Win | KR Linux | Evidence | Test | Open |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| SCR-01 | d4fc7c0 | Leagues are open with Online Play | `build_parity_script.c` `kLeagues100`, `kLeaguesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | league-parity, build-parity |  |
| SCR-02 | d4fc7c0 | The League screen asks at once and every minute | `build_parity_script.c` `kLeagues100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | league-parity |  |
| SCR-03 | d4fc7c0 | Leaving the League keeps the mission summary | `build_parity_script.c` `kLeagues100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | league-parity |  |
| SCR-04 | d4fc7c0 | The map points at what is new after the League | `build_parity_script.c` `kLeagues100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | league-parity |  |
| SCR-05 | d4fc7c0 | The new league is asked for as a round ends | `build_parity_script.c` `kLeagues100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | league-parity |  |
| SCR-06 | d4fc7c0 | The new league replaces the ended one | `build_parity_script.c` `kLeagues100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | league-parity |  |
| SCR-07 | d4fc7c0 | XP multiplier of a division, for missions and HUD | `build_parity_script.c` both league tables | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity-behaviour |  |
| SCR-08 | d4fc7c0 | Cores, keys and weapons are picked up from farther away | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-09 | d4fc7c0 | Mortar plants lead their target as in 1.06 | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-10 | d4fc7c0 | Phasing Leaper jump attack | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-11 | d4fc7c0 | Sniper pause | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-12 | d4fc7c0 | Flamethrower turret radius | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-13 | d4fc7c0 | Blob aim assist | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-14 | d4fc7c0 | Teleporting enemies can be hit for half a second | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-15 | d4fc7c0 | Trophy without a shot needs a mission | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-16 | d4fc7c0 | Hit perks are for enemies | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-17 | d4fc7c0 | Arch Vile times and range | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-18 | d4fc7c0 | Unlocked place on the map without a wait | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-19 | d4fc7c0 | Menu focus distance | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-20 | d4fc7c0 | Collision layer of five kinds of scenery | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-21 | d4fc7c0 | 41 area circles keep their corners | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-22 | d4fc7c0 | Arch Vile can end its attack early | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-23 | d4fc7c0 | Slowdown in the poison cone | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-24 | d4fc7c0 | Menus after the stick is let go | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-25 | d4fc7c0 | A slowed Brute rushes slower | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-26 | d4fc7c0 | A Wraith needs a target with a place | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-27 | d4fc7c0 | Effects of no player use the first camera | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-28 | d4fc7c0 | Background behind a fading text | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-29 | d4fc7c0 | Size at which a shield is hit | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-30 | d4fc7c0 | Way out of an empty hive | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-31 | d4fc7c0 | Hive boss comes first | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-32 | d4fc7c0 | Chance of a second weapon upgrade | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-33 | d4fc7c0 | Hero level cap 299 | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | level-cap, build-parity |  |
| SCR-34 | d4fc7c0 | Every reward room pays | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-35 | d4fc7c0 | Combat music follows aliens | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-36 | d4fc7c0 | Click of an empty weapon | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-37 | d4fc7c0 | No prompt for a dead player | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-38 | d4fc7c0 | Captains of Havre leave on a restart | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-39 | d4fc7c0 | Explosive trophy counts kills | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-40 | d4fc7c0 | Limit of a negative bonus | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-41 | d4fc7c0 | Poison cloud every quarter of a second | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-42 | d4fc7c0 | Colours of the mortar boss shells | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-43 | d4fc7c0 | Explosion damage above level 35 | `build_parity_script.c` `kFixes100`, `kFixesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity, build-parity-behaviour |  |
| SCR-44 | d4fc7c0 | Melee kills counted once | `build_parity_script.c` `kFixesKr` | N a | N a | N a | N a | P o | P o | W run_136 L run_134 | build-parity-behaviour |  |
| SCR-45 | d4fc7c0 | XP inside a level is kept when 1.06 opens an older hero | `build_parity_script.c` `kFixes106` | - | - | P o | P o | - | - | W run_136 L run_134 | level-cap, build-parity |  |
| SCR-46 | d4fc7c0 | Cores can be taken out of a weapon | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity-behaviour |  |
| SCR-47 | d4fc7c0 | A new respawn beacon makes the old one explode | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity-behaviour |  |
| SCR-48 | d4fc7c0 | Kills of each enemy in the BESTIARY | `build_parity_script.c` `kFixes100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity-behaviour |  |
| SCR-49 | d4fc7c0 | Kills, shots and accuracy in STATUS | `build_parity_script.c` `kStatus100`, `ultrawide_layout.cpp` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | six-difficulties |  |
| SCR-50 | d4fc7c0 | Squads made on BATTLES | `build_parity_script.c` `kSquads100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity-behaviour |  |
| SCR-51 | d4fc7c0 | Hosting Preferences reach those squads | `script_hook.cpp` `script_squad_sites_add` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity |  |
| SCR-52 | d4fc7c0 | Six difficulty levels, unlocked in turn | `build_parity_script.c` `kDifficulties100`, `kDifficultiesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | six-difficulties |  |
| SCR-53 | d4fc7c0 | Locked levels cannot be chosen, and say why | `build_parity_script.c` `kDifficulties100`, `kDifficultiesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | six-difficulties |  |
| SCR-54 | d4fc7c0 | Icons, locks and colours of the levels | `build_parity_script.c` `kDifficulties100`, `kDifficultiesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | six-difficulties |  |
| SCR-55 | d4fc7c0 | The last choice is focused, alone and in a squad | `build_parity_script.c` `kDifficulties100`, `kDifficultiesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | six-difficulties |  |
| SCR-56 | d4fc7c0 | Two levels of the Ark Ship | `build_parity_script.c` `kDifficulties100`, `kDifficultiesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | six-difficulties |  |
| SCR-57 | d4fc7c0 | Completed levels are saved and loaded | `build_parity_script.c` `kDifficulties100`, `kDifficultiesKr` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | six-difficulties |  |
| SCR-58 | d4fc7c0 | Ark Ship heroes count as level 30 | `build_parity_script.c` `kDifficulties100` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | six-difficulties |  |
| SCR-59 | d4fc7c0 | Five groups go in or stay out alone | `build_parity_script.c`, `exit_game_stream.cpp` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | build-parity |  |
| SCR-60 | d4fc7c0 | Routines held twice are shared where the block is full | `script_copies.c` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | build-parity |  |
| SCR-61 | d4fc7c0 | New code calls natives by their number | `build_parity_script.c` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | build-parity |  |
| SCR-62 | d4fc7c0 | What a departed player leaves is removed | `src/departed_player.c` | P t | P t | N a | N a | P t | P t | W run_136 L run_129 | departed-player |  |
| SCR-63 | 6245821 | Full League XP in a row, without covering the name | `league_row_script.c` | P t | P t | P t | P t | P t | P t | W run_136 L run_129 | bugreports07-league-xp |  |
| SCR-64 | this audit | A toxic pool hurts as far below it as in 1.06 | `build_parity_script.c` `kFixes100`, `kFixesKr` | P w | P w | N a | N a | P w | P w | W run_136 L run_134 | build-parity-behaviour | fixed by this audit (F-05), not run |
| SCR-65 | this audit | The others see a player's recoil, each shot once | `build_parity_script.c` "recoil seen by others" | P w | P w | N a | N a | P w | P w | - | build-parity-behaviour | not run |
| SCR-66 | this audit | The second level of the Ark Ship has the rewards of 1.06 | `build_parity_script.c` `kDifficulties100`, `kDifficultiesKr` | P w | P w | N a | N a | P w | P w | - | six-difficulties | not run |
| SCR-67 | this audit | Enemies and hazards have the health, damage, XP and timing of 1.06 | `launcher/balance_tables.cpp` | P w | P w | N a | N a | P w | P w | - | balance-parity | not run |
| SCR-68 | this audit | The Arch Vile spreads its damage over the longer attack | `build_parity_script.c`, `balance_tables.cpp` | P w | P w | N a | N a | N a | N a | - | balance-parity | corrects a change of this version, not run |
| SCR-69 | this audit | Every battleship has a room with a reward | `launcher/balance_tables.cpp` | P w | P w | N a | N a | P w | P w | - | balance-parity | not run |
| SCR-70 | this audit | Gear at the added difficulties is as rare as in 1.06 | `src/loot_rarity.c` | P w | P w | N a | N a | P w | P w | - | balance-parity | not run |
| SCR-71 | this audit | A lasting toxic pool sleeps far from the players and shows its effect as in 1.06 | `build_parity_script.c` `kFixes100`, `kFixesKr` | P w | P w | N a | N a | P w | P w | - | build-parity-behaviour | not run |
| SCR-72 | this audit | Missions that replace enemies use the soldiers of 1.06 | `launcher/balance_tables.cpp` | P w | P w | N a | N a | N a | N a | - | balance-parity | not run |

### Words and languages

| ID | Commit | Change | File and function | EUR 1.00 Win | EUR 1.00 Linux | EUR 1.06 Win | EUR 1.06 Linux | KR Win | KR Linux | Evidence | Test | Open |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| TXT-01 | d4fc7c0 | League names of 1.00 in its text blocks | `league_names.c` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity-behaviour |  |
| TXT-02 | d4fc7c0 | Names of levels four to six in every language | `text_fix_stream.cpp` | P o | P o | N a | N a | P o | P o | W run_136 L run_134 | build-parity-behaviour, six-difficulties |  |
| TXT-03 | d4fc7c0 | Second level of the Chinese of 1.00 | `text_fix_stream.cpp` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity-behaviour |  |
| TXT-04 | d4fc7c0 | "Remove Core" and "Create Squad" | `text_fix_stream.cpp` | P o | P o | N a | N a | N a | N a | W run_136 L run_134 | build-parity-behaviour |  |
| TXT-05 | 6e3b53d | T1: a language that fails leaves the others in place | `text_fix_stream.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | text-languages |  |

### Saves

| ID | Commit | Change | File and function | EUR 1.00 Win | EUR 1.00 Linux | EUR 1.06 Win | EUR 1.06 Linux | KR Win | KR Linux | Evidence | Test | Open |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| SAV-01 | d4fc7c0 | 1.00 and 1.06 each keep their own state of a character | `src/unx/save_heroes.cpp` `settle_heroes` | P t | P t | P t | P t | - | - | W run_136 L run_134 | save-builds | KR has a save folder of its own |
| SAV-02 | d4fc7c0 | Completed levels come back after version 0.3.0 saved | `src/unx/save_heroes.cpp` `KeepLevels` | P t | P t | N a | N a | P t | P t | W run_136 L run_134 | save-builds |  |
| SAV-03 | 6e3b53d | S1, S9, S11: the lock lives as long as the save is open | `src/runtime_savedata.c` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | shared-profile |  |
| SAV-04 | 6e3b53d | S2: opening a save changes nothing | `src/unx/save_heroes.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | save-builds |  |
| SAV-05 | 6e3b53d | S3, S4: damaged saves are kept first | `src/unx/whole_file.h` `KeepCopy` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | save-builds |  |
| SAV-06 | 6e3b53d | S5: a slot of another character is left alone | `src/unx/save_heroes.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | save-builds |  |
| SAV-07 | 6e3b53d | S6: large characters | `src/unx/save_heroes.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | save-builds |  |
| SAV-08 | 6e3b53d | S7: made-up files are refused | `src/unx/save_heroes.cpp` `Decode` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | save-builds |  |
| SAV-09 | 6e3b53d | S8: a read error is not an absent save | `whole_file.h` `ReadWhole` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | save-builds |  |
| SAV-10 | 6e3b53d | S10: a deletion waits its turn | `src/runtime_savedata.c` `save_delete` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | shared-profile |  |
| SAV-11 | 6e3b53d | S12: the copy kept for another build | `src/runtime_savedata.c` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | shared-profile |  |
| SAV-12 | 6e3b53d | S13: without a lock, read only | `src/runtime_savedata.c` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | shared-profile |  |
| SAV-13 | 6e3b53d | S14: two ways to one save | `file_lock.h`, `src/runtime_savedata.c` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | shared-profile |  |
| SAV-14 | 6e3b53d | S15: a writer that knows no lock | `src/runtime_savedata.c` `keep_other_save` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | shared-profile |  |
| SAV-15 | 6e3b53d | S16: the end of the game waits for a save | `src/runtime_online.cpp` `runtime_online_leave` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | shared-profile | LoadExec path fixed by this audit (F-03), by reading |
| SAV-16 | this audit | A game that ends itself waits for the save and the marks | `runtime_services.c` `load_exec` | P w | P w | P w | P w | P w | P w | - | load-exec | not run |
| SAV-17 | this audit | A drive that refuses a flush saves; a disk error fails | `disk_sync.h`, `whole_file.h`, `runtime_savedata.c` | P w | P w | P w | P w | P w | P w | - | shared-profile | not run |
| SAV-18 | this audit | A drive that turned read-only fails the flush of the save folder | `src/runtime_savedata.c` | - | P w | - | P w | - | P w | - | shared-profile | not run; Windows flushes the rename itself |
| SAV-19 | this audit | Interrupted calls end as a failure instead of never | `src/interrupted.h`, `disk_sync.h`, `file_lock.h`, `runtime_savedata.c` | - | P w | - | P w | - | P w | - | shared-profile | not run; Windows has no such interruption |

### Integrity of characters

| ID | Commit | Change | File and function | EUR 1.00 Win | EUR 1.00 Linux | EUR 1.06 Win | EUR 1.06 Linux | KR Win | KR Linux | Evidence | Test | Open |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| INT-01 | 9b2852d | Only a cheat that had an effect marks a character | `script_hook.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | cheat-integrity, cheat-integrity-proof |  |
| INT-02 | 85a332c | A mark keeps its cause | `unx_integrity.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | integrity-recovery |  |
| INT-03 | 9799802 | One recovery of a mark of 0.3.0 | `unx_integrity.cpp`, `recovery.js` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | integrity-amnesty, integrity_amnesty.test.js |  |
| INT-04 | 9799802 | A mission says when it began | `mission_clock.h`, `script_hook.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | integrity-amnesty |  |
| INT-05 | 6e3b53d | I1: marks are on the disk before the game goes on | `whole_file.h` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | shared-profile |  |
| INT-06 | 6e3b53d | I2: games take turns at the record | `unx_integrity.cpp` `Turn` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | shared-profile |  |
| INT-07 | 6e3b53d | I3: the history survives damage | `unx_integrity.cpp` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | shared-profile |  |
| INT-08 | 6e3b53d | I4: a mark that cannot be written waits in a file | `unx_integrity.cpp` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | shared-profile |  |
| INT-09 | 6e3b53d | I5: a save that waits is read again | `runtime_integrity.cpp` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | cheat-integrity |  |

### Online, leagues and the Worker

| ID | Commit | Change | File and function | EUR 1.00 Win | EUR 1.00 Linux | EUR 1.06 Win | EUR 1.06 Linux | KR Win | KR Linux | Evidence | Test | Open |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| ONL-01 | 1ef54bc | A mission sent again counts once | `mission_runs.h` | P t | P t | P t | P t | P t | P t | W run_136 L run_129 | bugreports04-xp |  |
| ONL-02 | 1ef54bc | Requests name their character | `unx_router.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_129 | bugreports04-xp, unx |  |
| ONL-03 | 1ef54bc | XP above 10,000,000 a mission counts | `rankings.js` | P t | P t | P t | P t | P t | P t | W run_136 L run_111 | bugreports04.test.js | published |
| ONL-04 | 1ef54bc | Country totals from kept sums | `country_totals.js` | P t | P t | P t | P t | P t | P t | W run_136 L run_099 | country_totals.test.js | published |
| ONL-05 | 6245821 | League XP above 32 bits | `league_score.cpp`, `rankings.js` | P t | P t | P t | P t | P t | P t | W run_136 L run_129 | bugreports07-league-xp, bugreports07.test.js |  |
| ONL-06 | 6245821 | Long numbers on the Rankings page | `rankings_page.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_129 | bugreports07-launcher, rankings |  |
| ONL-07 | d4fc7c0 | Protocols 2, 3 and 4 keep changed games apart | `online_version.cpp` `online_protocol` | P o | P o | - | - | P o | P o | W run_136 L run_134 | build-parity, league-parity | 1.06 stays at protocol 1 |
| ONL-08 | d4fc7c0 | The protocol follows what was really installed | `loader.c`, `runtime_online_scripts_ready` | P o | P o | P o | P o | P o | P o | W run_136 L run_134 | build-parity |  |
| ONL-09 | d4fc7c0 | Three builds in one league group | `rankings.js` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | league-parity, league_build_parity.test.js |  |
| ONL-10 | 6e3b53d | W1, W2, W3: scores of unverified characters, admission and lists | `rankings.js`, `unx.js` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | worker_final.test.js | published |
| ONL-11 | this audit | Corrected scripts never run with the old tables, nor under a protocol that is not theirs | `src/loader.c` | P w | P w | - | - | P w | P w | - | balance-parity | not run |

### Installation, data folder and DLC

| ID | Commit | Change | File and function | EUR 1.00 Win | EUR 1.00 Linux | EUR 1.06 Win | EUR 1.06 Linux | KR Win | KR Linux | Evidence | Test | Open |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| INS-01 | 8550a37 #27 #31 | Installation behind linked folders | `path_links.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | issue27-game-install |  |
| INS-02 | 8550a37 | A list of installed files; the player's are kept | `installed_files.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | issue27-game-install, game-install |  |
| INS-03 | 8550a37 | Known files of versions installed without a list | `known_game_files.h` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | issue27-game-install |  |
| INS-04 | 8550a37 | DLC removal keeps other files | `addon_install.cpp` `RetireAddon` | - | - | P o | P o | - | - | W run_136 L run_134 | issue27-game-install, addon-install |  |
| INS-05 | 8550a37 | Answers of file dialogs, cut names and addresses | `install_source.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | issue27-game-install |  |
| INS-06 | 8550a37 | Data folder is found once and kept | `paths.cpp` `FindDataFolder` | P o | P o | P o | P o | P o | P o | W run_136 L run_130 | paths, recomplauncher |  |
| INS-07 | 6e3b53d | D1, D2: what a refusal says | `game_install.cpp` | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | issue27-game-install |  |
| INS-08 | 2d58931 PR #32 | Bazzite and RecompLauncher layouts | tests only | P t | P t | P t | P t | P t | P t | W run_136 L run_134 | issue27-game-install, recomplauncher |  |
| INS-09 | this audit | Long Windows paths work, longer ones are refused with a reason | `long_path.h`, `paths.cpp`, `loader.c` | P w | - | P w | - | P w | - | - | shared-profile, paths | not run |

### Build, packages, logs and release

| ID | Commit | Change | File and function | EUR 1.00 Win | EUR 1.00 Linux | EUR 1.06 Win | EUR 1.06 Linux | KR Win | KR Linux | Evidence | Test | Open |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| BLD-01 | 6e3b53d | T1: the AppImage has a zlib of its own | `CMakeLists.txt`, `package-linux.sh` | - | P o | - | P o | - | P o | W run_136 L run_134 | build-parity | the finished AppImage is checked when it is packaged |
| BLD-02 | 08d0195 | UbuntuBuild and pinned AppImage runtime | `tools/package*.sh` | - | P a | - | P a | - | P a | W run_136 | tests/ubuntubuild_tests.ps1 | packages of 0.4.0 not made yet |
| BLD-03 | 6f8a342 | Reports of test runs | `tools/_validation.ps1` | P o | P o | P o | P o | P o | P o | W run_140 | tests/validation_tests.ps1 |  |
| BLD-04 | uncommitted | The log names version 0.4.0 | `src/run_header.h` | P w | P w | P w | P w | P w | P w | W run_136 | update-network | not run |
| BLD-05 | uncommitted | Project version 0.4.0 in packages, updater and lobby | `CMakeLists.txt` | P w | P w | P w | P w | P w | P w | W run_136 | update-network | not run |
| BLD-06 | this audit | Detailed log in the game's own process after a failed installation | `game_process.cpp`, `loader.c` | P w | - | P w | - | P w | - | W run_136 | launcher-startup | fixed by this audit (F-04), not run |

## How each area reaches the three builds

**Hooks in the executables.** Each build has its own addresses, and each hook checks the original bytes first:

| Hook | EUR 1.00 | EUR 1.06 | KR |
|---|---|---|---|
| Creation of particle effects | `0xf7c40` | `0xfa9a0` | `0xf8800` |
| Heap of the counters | `0x12a22b0` | `0x12a7430` | `0x12a3530` |
| Frame update | `0xf20e0` | `0xf4e40` | `0xf2ca0` |
| Simulation steps | `0xf1b90` | `0xf48f0` | `0xf2750` |
| Frame rate | `0x2507b0` | `0x253f10` | `0x2513c0` |
| Frame rate at startup | `0x1402f4f` | `0x140996f` | `0x140518f` |

**Script sites.** All sites of the interpreter hook (110 in EUR 1.00, 114 in 1.06, 113 in KR) match the prepared scripts once each. The
changes of `build_parity_script.c` that existed at the first pass (275: 182 in EUR 1.00, 92 in KR, 1 in 1.06) start from the right bytes, their
jumps land on instructions, and they overlap neither each other nor the port's other sites that could be read. No site lies inside a routine that
is shared to save room. Those of F-05, F-09 and F-10
came later: their original bytes match the prepared scripts and no entry overlaps another; the rest is checked by their suites, not run.

**Shaders.** KR uses the shaders of 1.06 under the same hashes. EUR 1.00 has the same code under other hashes. The passes go by structure, not by hash. An
append in a loop is found in 238 shaders of EUR 1.00, 240 of 1.06 and 239 of KR.

**Platforms.** The scripts, hooks, shader passes, timing, saves and online code are compiled from the same files on both. Separate code exists for file
locks, the window and mouse grab, starting the game process, updates and packages; each of these pairs was compared.

**Online.** The same build meets across Windows and Linux. Different builds never meet, as before. Protocol 2 has the fixes and the levels, 3
the fixes, 4 the levels, 1 neither; it is chosen after the scripts were changed. League points and rankings are shared by the three builds. The lobby
service needs no change for anything in this audit.

## Cheats

The count of 8 is the settings, the count of 11 adds the three actions of the in-game menus. Nothing was lost since v0.3.0. Each one has its
sites in the three builds and the same code on Windows and Linux, so the columns for builds and platforms hold for every row.

| Name | Launcher | F1 and F10 | INI | EUR 1.00, EUR 1.06, KR, Windows and Linux | Marks the character | Suite |
|---|---|---|---|---|---|---|
| Infinite Health | yes | yes | yes | in place | when it changed the game | `aln-cheats-tests`, `aln-script-hook-tests` |
| Infinite Ammo | yes | yes | yes | in place | when it changed the game | `aln-cheats-tests`, `aln-script-hook-tests` |
| Infinite Rush | yes | yes | yes | in place | when it changed the game | `aln-cheats-tests`, `aln-script-hook-tests` |
| Fast Cooldowns | yes | yes | yes | in place | when it changed the game | `aln-cheats-tests`, `aln-script-hook-tests` |
| Movement Speed | yes | yes | yes | in place | when it changed the game | `aln-cheats-tests`, `aln-script-hook-tests` |
| Damage Multiplier | yes | yes | yes | in place | when it changed the game | `aln-cheats-tests`, `aln-script-hook-tests` |
| No Clip | yes, one session | yes | no, never saved | in place | when it changed the game | `aln-cheats-tests`, `aln-script-hook-tests` |
| Stealth Mode | yes | yes | yes | in place | when it changed the game | `aln-cheats-tests`, `aln-script-hook-tests` |
| Add 10 Ability Points | no, action | yes | no | in place | when it changed the game | `aln-cheats-tests`, `aln-script-hook-tests` |
| Level Up | no, action | yes | no | in place | when it changed the game | `aln-cheats-tests`, `aln-script-hook-tests` |
| Add XP Multiplier | no, action | yes | no | in place | when it changed the game | `aln-cheats-tests`, `aln-script-hook-tests` |

Those two suites are not in the filter below: the cheats did not change since v0.3.0 in what they do. What was confirmed by playing is in
[Cheats](CHEATS.md).

## Limits

| Limit | Builds | State | Kind |
|---|---|---|---|
| Local co-op | not in EUR 1.00, KR | blocked by a proven dependency | engine functions and script code that exist only in 1.06 |
| European DLC, armor sets, armor paint, bullet colours | not in EUR 1.00, KR | not applicable | content and rights of 1.06 |
| Communication messages, ammo colours, laser weapons, vortex grenade | not in EUR 1.00, KR | blocked by a proven dependency | texts, assets and add-on content |
| Weekly missions and their modifiers | none | not applicable | data of a server that is gone. In 1.06 this includes enemies that know where the players are, which gives them a sight of 100 |
| Shield of the respawn beacon | not in EUR 1.00 | blocked by a proven dependency | its dome scene, the object that turns weapons off and two physics functions (`havok_shape_new_triangle`, `rigidbody_set_one_sided`) are not in that build's import table. Room in the scripts is not what blocks it |
| Harder Ark Ship layouts | not in EUR 1.00, KR | missing content | four rooms that only 1.06 has, see below |
| Text room | all | - | the names fit in the Russian block of EUR 1.00 with 7 bytes left. The room left in the scripts was last measured before F-05, F-09, F-10 and F-18, which add about 1,150 bytes of code to each older build; `aln-build-parity-tests` checks that it still fits, not run |

Competitive differences that remain: players of 1.06 can use the DLC weapons, and players of KR and 1.06 the beacon's shield. They share leagues with
players who cannot.

**Harder Ark Ship layouts: settled.** Above difficulty zero the script of 1.06 asks for `dreadnought_difficult` and a number. `levelgen_new` hands that name to
the Lua scripts in `stream.dat`: `Levelgen.build_level` looks it up in `level_configs`, which leads to `config_dreadnought_difficult1` and `5`. They differ
from the plain layouts in two room groups, which use `fire_hazard_room_05` to `08`. The outline, gameplay and geometry of these four rooms are in no block of
EUR 1.00 or KR. The other rooms are there, but a layout without the four would be another level, not that of 1.06. Copying them from 1.06 would be copying
the game's content, so nothing was changed. The rewards of the second level (F-10) do not depend on it.

## What was read last

**Scripts.** All code of KR was compared with that of 1.06 with its context:

| KR beside 1.06 | Pieces |
|---|---|
| Distinct pieces that differ | 4,990 |
| Only laid out differently: jumps, order, debug lines | 478 |
| Name something only 1.06 has: co-op, add-on, weekly missions | 2,071 |
| Classified by the kind of change | 2,441 |

Without their context these are 1,594 distinct changes. Two groups had not been read one by one: **440** known only by their routine, and **459** left out
because of the words in them. All **899 were read**, and none is left unknown. They held one official fix that was missing, the sleep and the
effect of a lasting toxic pool (F-18). F-19 to F-21 come from the tables and from the port's own code.

| Category | Of the 440 | Of the 459 |
|---|---|---|
| 03 Same result, written another way | 12 | 48 |
| 05 Debugging, statistics, and the AI that plays by itself | 38 | 22 |
| 06 Looks | 26 | 30 |
| 07 Official fix | 3 | 0 |
| 13 Rewards | 2 | 0 |
| 14 Several local players and players of other games | 161 | 169 |
| 15 Progress and saves | 13 | 18 |
| 16 Menus and HUD | 103 | 139 |
| 17 Sound | 1 | 3 |
| 18 Only for content 1.06 brought | 81 | 30 |
| 01 Moved, 02 other index | 0 | 0 |
| 04 Never reached, 08 balance, 09 AI, 10 damage, 11 health, 12 XP, 19 natives, 20 unknown | 0 | 0 |

Categories 01 and 02 were already set aside when the pieces were counted. The three official fixes are the two of F-18 and the poison cloud, which the port already had.
A piece got its category from the names it uses and its routine, and by hand where those did not decide; one that fits several is counted once. Every piece is
listed under [Script pieces](#script-pieces).

EUR 1.00 and KR differ in 1,225 and 725 pieces, counted from each side.

**An ability no player meets.** KR and 1.06 have a 13th ability of captains, a field that stands still. All three builds draw from the first 12; the 13th
can only be forced by a debugging key. EUR 1.00 was left without it.

**Block 52** was compared again by this method together with all other code. No further correction was found in its 66 machines.

**Data.** The tables of aliens, hazards, gear, drops, upgrades, players and levels were compared number by number, and the Lua scripts by file. Besides F-13,
F-15, F-16 and F-19 only add-on content, heights of rooms, menu layout and looks differ; four Lua files of menus and looks were not read line by line.

**Health when it is built again: settled, no defect.** The earlier text said that 1.06 keeps the share of health and the older builds fill it, in 28 places. The
28 places are where the health of a player, alien or boss is first made. All three builds make it whole. 1.06 reads a share there that only one rule
sets: half health for a second local player who comes back, and local co-op exists only in 1.06. When the highest health changes, the three builds
keep the share with the same code. None of the 28 needed a change; `aln-balance-parity-tests` runs that code in each build.

Candidates seen and not ported, because the reading does not show an official fix:

| Difference | What is missing to decide |
|---|---|
| Changes in the AI that plays a character by itself (it looks like a test tool) | whether a player can ever reach it |
| 1.06 sets the two sight flags of bosses through helper functions that can also turn them off | a call that turns one off; every call read turns it on, as KR does |
| 1.06 hides the floating text of a research item while the item is asleep far from the camera | whether it can be seen on screen in the older builds |
| A physics filter call is gone from one routine of 1.06 | what the routine does |

**Sound of a burst weapon: settled.** The shot counter test before the sound is the same in KR and 1.06. 1.06 adds `disable_shooting_sound`, which
only two add-on weapons set, and the split-screen parts. Nothing is missing in the older builds.

**Hook for departed players: settled.** The list belongs to the manager of sleeping objects. In each build it is used by the code that adds an entry, finds one
by its number, marks its data as in use, frees the list, and moves every entry to the game's own objects when they are built again. 1.06 has one more
use, the removal the hook adds. Nothing of the list is sent to others as such. Without the hook an entry of a player who left can come back when the objects are
built again, as in the released game. That changes no message and no format, so protocols 2 and 3 stay right when the hook cannot be installed. The rarity
hook (F-16) decides only what the own game drops, and does not affect the protocol either.

**Long paths.** The launcher, the game and the update helper switch long paths on for the whole process before the first file is opened. Paths of 240, 259,
260, 261, 330 and 450 characters, with spaces and accents, are now used by the tests of the shader and pipeline store, the file kept after a graphics fault, an
update with its undoing and its job, installed add-ons and Bug Reports, besides those of saves, the record and folders. A name of 255 characters works and one of 256
fails cleanly. A network share is checked as text only: it was never tried on a real one.

**Interrupted calls.** After 100 in a row the call counts as failed (F-20). For folders on Linux, "no permission" and "not supported" still count as done,
because the files inside were already flushed; the log says it once.

**Health.** `aln-balance-parity-tests` runs the 28 places that make a health, the respawn, the revival with a share, a hit, healing and a new highest
health with the code of each build. Joining, leaving, host and client use the same places; a session with two games was not simulated.

**The two that were only read.** GPU-22, builds with clang and libc++ 23, is on Linux; BLD-02 is the Linux build environment and the AppImage runtime. Their suites
(`aln-shader-translate-tests` and `tests/ubuntubuild_tests.ps1`, which replaces the network and the distribution) are now in the filter. What stays unproven is a
build with that exact toolchain, and the finished packages, which `tools\test.ps1 -Release` checks.

## Changes whose last pass is out of date

The 94 changes marked `P o`. Each has its suite in the filter on every platform it applies to, so none depends on the full run. All of them wait for a
new run.

| Changes | Builds | Windows | Linux | Suite | In the filter | Only in the full run | Last pass |
|---|---|---|---|---|---|---|---|
| GPU-10 | 1.00, 1.06, KR | yes | yes | bugreports01-shader | yes | - | W run_136 L run_059 |
| INP-02 | 1.00, 1.06, KR | yes | yes | aim-camera | yes | - | W run_136 L run_067 |
| INP-06 | 1.00, 1.06, KR | yes | yes | mouse-input, mouse-launcher | yes | - | W run_136 L run_134 |
| INP-07, INP-08, INP-09, INP-12 | 1.00, 1.06, KR | yes | yes | mouse-input | yes | - | W run_136 L run_134 |
| INP-10 | 1.00, 1.06, KR | yes | yes | mouse-input, mouse-aim | yes | - | W run_136 L run_134 |
| INP-11 | 1.00, 1.06, KR | yes | yes | mouse-launcher | yes | - | W run_136 L run_067 |
| SCR-01 | 1.00, KR | yes | yes | league-parity, build-parity | yes | - | W run_136 L run_134 |
| SCR-02, SCR-03, SCR-04, SCR-05, SCR-06 | 1.00 | yes | yes | league-parity | yes | - | W run_136 L run_134 |
| SCR-07 | 1.00, KR | yes | yes | build-parity-behaviour | yes | - | W run_136 L run_134 |
| SCR-08, SCR-09, SCR-10, SCR-11, SCR-12, SCR-13, SCR-14, SCR-15, SCR-16, SCR-17, SCR-18, SCR-19, SCR-20, SCR-21, SCR-22 | 1.00 | yes | yes | build-parity, build-parity-behaviour | yes | - | W run_136 L run_134 |
| SCR-23, SCR-24, SCR-25, SCR-26, SCR-27, SCR-28, SCR-29, SCR-30, SCR-31, SCR-32, SCR-34, SCR-35, SCR-36, SCR-37, SCR-38, SCR-39, SCR-40, SCR-41, SCR-42, SCR-43 | 1.00, KR | yes | yes | build-parity, build-parity-behaviour | yes | - | W run_136 L run_134 |
| SCR-33 | 1.00, KR | yes | yes | level-cap, build-parity | yes | - | W run_136 L run_134 |
| SCR-44 | KR | yes | yes | build-parity-behaviour | yes | - | W run_136 L run_134 |
| SCR-45 | 1.06 | yes | yes | level-cap, build-parity | yes | - | W run_136 L run_134 |
| SCR-46, SCR-47, SCR-48, SCR-50, TXT-01, TXT-03, TXT-04 | 1.00 | yes | yes | build-parity-behaviour | yes | - | W run_136 L run_134 |
| SCR-49, SCR-58 | 1.00 | yes | yes | six-difficulties | yes | - | W run_136 L run_134 |
| SCR-51 | 1.00 | yes | yes | build-parity | yes | - | W run_136 L run_134 |
| SCR-52, SCR-53, SCR-54, SCR-55, SCR-56, SCR-57 | 1.00, KR | yes | yes | six-difficulties | yes | - | W run_136 L run_134 |
| SCR-59, SCR-60, SCR-61, ONL-08 | 1.00, 1.06, KR | yes | yes | build-parity | yes | - | W run_136 L run_134 |
| TXT-02 | 1.00, KR | yes | yes | build-parity-behaviour, six-difficulties | yes | - | W run_136 L run_134 |
| SAV-03, SAV-10, SAV-11, SAV-12, SAV-13, SAV-14, SAV-15, INT-05, INT-06, INT-07, INT-08 | 1.00, 1.06, KR | yes | yes | shared-profile | yes | - | W run_136 L run_134 |
| SAV-05, SAV-09 | 1.00, 1.06, KR | yes | yes | save-builds | yes | - | W run_136 L run_134 |
| INT-09 | 1.00, 1.06, KR | yes | yes | cheat-integrity | yes | - | W run_136 L run_134 |
| ONL-07 | 1.00, KR | yes | yes | build-parity, league-parity | yes | - | W run_136 L run_134 |
| INS-04 | 1.06 | yes | yes | addon-install | yes | - | W run_136, none on Linux |
| INS-06 | 1.00, 1.06, KR | yes | yes | paths, recomplauncher | yes | - | W run_136 L run_130 |
| BLD-01 | 1.00, 1.06, KR | - | yes | build-parity | yes | - | W run_136 L run_134 |
| BLD-03 | 1.00, 1.06, KR | yes | yes | tests/validation_tests.ps1 | yes | - | W run_140 |

## Tests

```
tools\test.ps1 -Filter Release040Parity -Jobs 4
```

No `-Build` is needed: a test program that is missing or older than its sources is built. `-Build` also fetches dependencies from the network.

The filter runs 45 suites on Windows and 41 on Linux; the other 4 are PowerShell scripts. 24 of the suites name the builds they read. A build whose files are
missing, or that a suite did not read, makes the suite fail instead of passing. 722 counter-proofs are registered on each platform.

| Mistake put in on purpose | Where it is caught |
|---|---|
| One build left as released | `aln-build-parity-tests` (`CUSA04430-left-as-released`), `aln-build-parity-behaviour-tests` (`without-...`) |
| A build dropped from a suite or not read | `issue_selection_tests.ps1`, `validation_tests.ps1` |
| Addresses of another build | `aln-aim-camera-tests`, `aln-effect-counts-tests` |
| Unknown code, failed patch | `aln-build-parity-tests`, `aln-effect-counts-tests` |
| Wrong protocol | `aln-build-parity-tests`, `aln-league-parity-tests` |
| Wrong name or language | `aln-build-parity-behaviour-tests`, `aln-text-languages-tests` |
| Exit of the game that does not wait for the save | `aln-load-exec-tests` |
| Save lock left out | `aln-shared-profile-tests`, `aln-save-builds-tests` |
| Numbers, rewards or rarity of the older build; a table one byte too large, a failed packing or unpacking | `aln-balance-parity-tests` |
| A call that is interrupted without an end | `aln-shared-profile-tests` |
| Suite left out on one platform | `issue_selection_tests.ps1` |

Reports used as evidence: run_134 (after v0.3.0 review, 92 of 92 suites, 50 on Windows and 42 on Linux) and run_136 (all of Windows, 193 of 195; the two
that failed passed in run_140 and run_141). `aln-true-ultrawide-tests`, `aln-update-network-tests`, `aln-launcher-startup-tests` and `aln-addon-install-tests` have no recorded pass on Linux
yet. The runs that included Linux were chosen by issue or batch and none held these four, which is why; all four are in the filter and build from
the same list on both platforms. The last Linux pass of several others is older than run_134, as the matrix shows.

Since then run_143 passed all 198 suites of Windows as version 0.4.0, with the fixes above. In run_144 197 passed again and
`issue_selection_tests.ps1` ran out of time in PowerShell 7. The final review then changed saves, the integrity record and the runner (S17, S18
and I6 in [Review after v0.3.0](POST_030_REVIEW.md)): the suites of those wait for a new run, `-Filter Release040FinalReview`. All of Linux has
not run for v0.4.0.

## Script pieces

The 899 pieces by category. A name is the start of the SHA-1 of the piece; after the @ is its first place in the scripts of 1.06, counted in the unpacked
block from the start of the code, in hexadecimal.

**03 Same result, written another way, of the 440:** 5e1cb4@404f4 9c82b6@40531 b9ffe2@9b184 da9505@1599e5 02137b@25cd43 416e66@28fce4 5c7c71@2a8d76 65e261@2b253f 0ff626@2daebc c70dc7@2e69ce a3909d@4652e0 b9f9cd@576779

**03 Same result, written another way, of the 459:** d9cd23@33c6 fb6f38@ccdc 3f9d1e@14497 b19198@16d94 82cb23@255cc aeeb2c@2ece1 be75e3@2f706 d3adfd@34df1 a6a7fb@3fe5b b85015@40bde dc867c@60c73 d0dac4@6627d a38f2c@134e95 808f7b@15a4db a98ec4@174b56 40380b@1b1fad 11eb98@1bd39a b9202e@1c52d7 afe3ee@1c98ea d47629@2426ae 6c22e6@242846 b1af36@243f6b 4ede98@2502dc 87a2aa@25121c 998a0e@255169 1e04c1@256d37 b6be0b@25c4dd 13bd21@2a54f8 2e8c6c@2ab7f5 12ad62@2b726d 7e7670@2c2cc0 d87d86@2e7280 f7b812@313b6c a4d7c9@313ea1 37ab40@31481e 789263@3f3ac7 eb2a9d@519d7b 5783e5@51a031 f60d2a@51e881 9572a9@5562e9 60d65b@556b85 00bb71@559a0b f86406@55e083 89b123@56674b 0e3ab1@56b568 a61688@5727b9 e52ee8@5775f4 647f12@57ca51

**05 Debugging, statistics, and the AI that plays by itself, of the 440:** 633730@2cc1 2c19a8@2dcc f18241@27b79 3f56fd@b9970 1bbf37@c417b 7ad3c8@d8cd8 cfbc45@1112dd e3ce64@1113a0 a45603@149594 69f2e2@15ccf8 5d4c65@15ce0b 3952da@190ec1 3d750f@19160c adf084@19dcbd 256ae3@1a5983 255ee3@1c543d 716e26@24205b 0d4b9f@263b7d 5c1e3c@28490a 756015@2896fe 11a44e@294780 4b130a@2dd911 3441fe@2f6dd0 2ca1c7@301a87 506e7b@301b66 b2c6ce@36da14 009056@457817 c07259@563242 5badcb@563c6e f21489@566f23 38c7d5@568ec8 33f71b@59d222 75683e@59dc1a df67e6@59e1db 188f79@59e393 e6e1cd@59e707 c8365d@5a2b68 2d01c4@5a2b8c

**05 Debugging, statistics, and the AI that plays by itself, of the 459:** 89fa57@25bbe d208a3@999ea 63abac@b9ac2 ffc8b3@c4071 ff251d@c5c4a 268270@d91b1 a18a0b@d953e 849711@169f4f 9b568a@19154a 1a088d@19db94 def17b@19dc0d 2c3cbd@1c56a1 831890@1de7a4 575784@2402c1 d12bc9@25c954 6b6653@25c9d5 d0ac10@2b521f 761679@2d7722 902c0d@2e4c92 19d3bb@301b37 ca710f@333f54 d9670a@3a8bd6

**06 Looks, of the 440:** 25bcfd@9772 ad7fd9@97f8 9ad0fe@64903 4299ae@b9ca2 e82a7e@cf892 f8e1b9@17c379 b3ca18@1c993e 814a4b@1ca041 c86587@1e5ed7 0ae37b@23f402 e4b5e5@2a5afd 8e2fca@2ab639 e9a5ed@2b917b e34114@2d9798 c02bed@2dae53 11794d@399264 55b51f@39beb8 acb9a0@39c1f9 c9e9cf@3a9522 37908f@3a9646 57700a@3ad636 54f8e6@3c94cc d05a2e@4607f2 82b20f@4f538d 536d74@595bf6 144e03@5a2d78

**06 Looks, of the 459:** 57f535@b3d2 eb03ff@b7ae 9b4745@248e8 4644c4@6459e 1853c4@740e7 1caca5@b9b4d 3b1f5f@b9c7b 7eb5d2@bb656 485281@d5188 019c6c@dded0 63437e@119a47 b90c87@124aee f3d02f@15946d 765fa5@1d76fb ca0b31@1e94d0 80d1e5@243268 7a1fc5@244e99 f0fc91@24957b 05978b@2898a1 ab3d8a@2aa19c de6289@2d8042 46d16c@39948f 4192b6@3a9750 9c014e@3bd47c 4780cf@3c3f08 fa06ea@41e051 97cf9a@4253a9 8585f0@4298a9 435002@5a0763 16c2b7@5ab473

**07 Official fix, of the 440:** 3e15f7@314268 1b2d73@319696 ad7c4b@319cc4

**13 Rewards, of the 440:** 135aa1@2e68b8 d6debc@2e6a27

**14 Several local players and players of other games, of the 440:** 2ede96@649e 26abc7@856e 7a590d@8f28 c73f1c@d954 c5850c@daeb 38aea5@27c99 30a77f@3ff06 9dd1b8@5d820 2224e5@5dbcb b94acf@60514 6964d7@65a5e 1ddaeb@99ac6 6efac4@99b49 54eeb7@99c1a 3b7368@b9af4 0357e8@c4df4 5706c6@11cf07 344eea@11d051 988279@11d4e7 c63036@11de37 3526ae@11f1fb a7fd8f@12fafa 9e4beb@131d72 56a752@132482 5c3106@132f44 5a0d29@1330e1 987757@1340b8 eaffdc@1342fb 2a4a66@13467d 6dd18b@1472ad ca0ab9@14969b 272ac7@14afef c84151@14c376 29035e@150273 bed35f@1588b7 fc8615@158b82 31d5db@159412 4b5a67@159772 86f84c@15986a 81379c@159f2d d8500c@15a025 6561fe@15a8ec 7c7d82@15d73f 62fddc@15db9d 99ba99@16a3a2 0bd4da@16af3d 3fffc3@16af82 cab6f2@16b050 534d31@16ce89 3df627@16dccb fa47a2@16def8 63f730@16fc95 889870@19156e f8e3c4@191fb6 37a296@192f0d 4760e8@1955a8 541a87@19578b f171ce@195809 e7e7af@19629d 0765bf@196dbb 3bec73@196ebd 9c5a5a@196f2a 5d52f6@196f9a 40b056@1ab2c2 21b44e@1b0d50 70f2ee@1c31e7 ecf7aa@1c323e 0a2874@1cce0f 41db47@1cce53 9728a0@1ce1d5 a19f45@1de42a 93b04c@1e531a 1bf65c@1e5914 f28f9d@1e5956 777edf@20872e 4b7696@23ba4b 40c6ba@23ba7a 81c8d7@23f029 a0e24e@240373 b584ad@242318 752990@24287a f72014@242e57 91621a@243e4a bd2098@252c14 60dbfc@252dca a7fa11@252eed 6bdd58@252f96 077b0f@25859a 3ddbd2@25868c 2d60b5@258ab8 bb60ec@263cfe 3e9080@26433d 66b08c@2650dd 469cd6@2651d5 b9967a@265b76 37f5ea@284df2 ee8277@2ab565 a05aca@2b52f0 36d749@2b5353 d2250d@2b53a8 c8b874@2b5623 143daa@2b56b2 dfd9bc@2b7290 cd6833@2b73fe 25e226@2b8a71 538f79@2b8c69 978d2f@2b9cf4 ac93ab@2b9d38 73ac1f@2be139 c134c7@2cce94 488aed@2d00f7 8e2adb@2d0253 a30c79@2d03aa f515e1@2dc93a aa8a8a@2dcc7d 7e7a7d@2dce3e 328ffd@2dce95 3c61df@2dd5fa 4cef2a@2ddad4 5833bd@2ddb54 e45fbb@2df6cf 4f0d27@2e0373 78191a@2e43ed 12bed2@2f46e1 4671f9@300968 222783@36f845 a34496@3a8f4b c40dcb@3bdbf8 fa0291@3c0ace b4955e@4560c2 af2058@45616f 6cc570@4568a2 99e241@4572e3 a985f0@45814e 4c0227@47cd0a 0ab311@47cd73 3ae518@47d47b 3f727d@47d4df dc5f26@47f486 d0d947@47f55c f1104e@47fd5f 8f230b@47fece b3f6d7@4f1612 198d81@4f4c3b 9e5cd9@51dfc1 c807ac@51f0b1 4d5a6e@53a97f 71c602@5516ac 04530e@55f9d7 f83878@5607b1 1395df@562d9a e49a08@56a248 949e39@56a816 91865e@56b5f1 3233ee@56d704 cab8c1@56db08 0be813@56de23 7029cd@56df12 9525f5@56e4e6 4b7679@595816 d2dbd1@595cbf

**14 Several local players and players of other games, of the 459:** 48c1eb@319b 71fee4@32bd 406d79@3453 1d56fc@5a6c 77b56f@63c3 d2947e@80da b8436d@86cc 4ff73e@910e 98a840@cd2d 46bbd3@ce30 b84eba@df8a 36188c@e047 a71e00@1c2e9 1c4c93@22b78 54f7dd@22bcb 735656@28e8a 963f27@400cc 22d55d@4b172 066ebe@60d1a 707de9@9806d b9a449@99464 9b8545@99cb8 bd430e@9e676 e244cf@a26c1 0d31e8@a31e1 4a829a@a34bc 2cba1b@a3713 6b7b68@a5622 945415@b8da5 6e6aa7@b9bed 4fdfa6@dd62b 027c77@112307 8de20e@11cd55 6043cb@11d0c5 ab7c1e@11f1dc c675a1@121754 2a135b@1302ae c70dcf@130499 56f4e3@1305d3 f6a8ef@133613 dac8b7@134439 d1d9c8@146605 de0459@1472f7 f3896a@148133 485ec7@1483e8 0df372@14880a d903c2@14885b b055da@1494ec 7e8e39@149747 bade36@14b01d 63af34@1558ec f51726@157b24 f2a6cb@157c70 c6e909@157d9b 404e9f@157eb0 a70d5e@15880c ef3257@158c07 83e630@158f03 1d8faa@1591e7 249bf2@159256 2a8d23@15928b 889759@1592bd fb6015@159498 5bd960@159598 51bd0f@1595ea 028ec9@159671 3ae86a@1598ef 833de3@159954 d73602@159a21 01c384@15aab0 0dca99@15afcc aa784e@15b2d3 7a0ba7@15b754 7147d2@15c047 5ef4f7@15c125 93d3e3@15c3c4 82d24d@15c66b e38a66@15c8d9 0d268f@15e156 77826c@161825 51d967@1695d5 9a0eaa@16974e 17a0c9@169a09 3b089f@169bb3 e381f4@169dcc 8bb240@16a175 95751a@16a895 81ad19@16a919 9536dc@16a9b1 559e72@16aa34 80277c@16aafc 69595d@16b728 90c2b9@16c000 d83ecb@16c86c e2552c@16e000 6b680f@16e05f 258e23@16e084 e64686@16e309 ce9663@16fef7 a27b7d@18f9b2 1bf356@190f3f 315d20@191cca 117012@191d3f bee24c@192e90 9c44a7@19567b 2caef7@19db3a 74ace2@19dff7 e69913@19e73f 543a3d@1c13e3 07adac@1c3194 526475@1cbc32 af619f@1ce19a c9d77a@1d782f 7470b4@1de387 6c28f2@1de731 89be4b@2081f6 fabcb0@208b67 b9d994@23b9c2 15d3e6@23be1d 8c5b6c@23c590 9cd8e2@23c5ac 50cbd0@241f50 07f41e@242978 cd5ef0@244100 93e465@24fe2e 425a3a@2535fb fc96db@255031 7fd184@255182 8e0707@256273 f27708@2585de 1ec367@258602 1ec46b@258725 0bb7ac@25c493 2c9d94@264e95 535caa@2652a5 ab9a1c@266607 3cc93f@266f9e 5b16fa@267a0b 961479@2ad3d7 3efc86@2b1a5d ba118a@2b1ca8 69797d@2b5422 925970@2b63eb 3c4965@2b8962 758b22@2b9e12 d0a34a@2ba5f5 0831f7@2dbef4 50e922@2e711e 726377@3ab973 c02ed0@4300b8 c2e808@47b1a3 9344a6@47c9c7 6a1cc5@47de95 2513ef@47ded3 f12a47@47f52c 7b8c15@4a019b f87844@4a1328 ffb33a@51d112 4132f0@51d80f c29d5f@51f15c 844888@539bda fada53@556c6e ab5ffc@567eae e8fb9d@56a020 252548@56b14f 9c7bce@56dc87 402a6a@56de5a 84324d@56df89 73450b@5a6269

**15 Progress and saves, of the 440:** 9ec77e@c4465 c543d3@16b700 d24d31@1ce6e1 5afbb7@252907 ae1eb3@256055 ab4750@2e6ceb a7e2bf@2ffc38 be7d9b@2ffd3c 31eada@301622 23c1b1@305025 1e845e@36e106 10b55c@3a8ba6 54831a@56bcbb

**15 Progress and saves, of the 459:** cacee6@db66 90d733@24435 548fc9@25104 48e635@40c29 6c0c10@133edf 11b61b@134001 65bba7@134917 455e14@14c82a ea3947@15d936 3b1d76@161ca6 3b254e@163672 05a8cb@1a5e13 208e3f@1a5e38 dbacc5@25bede 19f4d5@2a4246 2b0680@2ddef4 2bb168@2fef81 b2e756@305064

**16 Menus and HUD, of the 440:** 048c92@3e84 d4ed88@90b5 ad8d1a@bde8 7be135@23a5e b34fad@23b7a 0dadb0@24802 a7d42c@257d5 80af33@25cb8 a7ed0b@2675e d0f337@2f93e 808142@371bc 5bc851@5e2c9 368e45@63031 fc5d3e@a83e9 a2b3fb@b73f4 f3cf8e@b9a55 732a8c@c6648 0c4dca@111502 4138c6@112580 94552a@12faa4 560b4e@131ae8 911959@148416 e4c42f@14fa69 d90bf5@153fbc 488598@15ab40 76db38@1a6b35 759138@1a710f ed5d94@1a73f7 1b5d64@1a7b7c 6ffbc3@1dcacc 25557f@1df64e 8f0d46@1df746 df6aef@1e54d0 81824c@23bd48 5369fb@23d016 a8a403@2421e1 1ae357@24f8c4 9bd398@25091d ec9159@288d78 a292d8@2aaa57 788be5@2ab44e 93ae76@2ab88b c2350c@2abb6b 2c2da9@2b1bc2 0f13d9@2b27e1 7d3ca3@2b3176 f30f21@2b31cb b6996a@2b327b 0a2651@2b54b5 e9e50f@2b5e08 9545bd@2b6155 510fad@2b6e32 c3e14b@2b717d 9eebf9@2b7206 91dd7b@2b7433 a458dc@2b7a22 a0e4b5@2b8dde e55e6d@2b8edd 2b8ad7@2b9009 1c899f@2b9049 85e1bd@2b90af f4c536@2b927b 2b1e4f@2b9da5 921a04@2bab9c 381a44@2bccea 496dcb@2d9cbd 4332d5@2dd757 aa3da9@2e0712 357cd3@2ffbbd 7bfed5@301c85 a09d9e@302452 e64a37@310ca4 93101b@310d08 dc7175@39b67a b9c16f@39ba6e e85645@3bd6f9 787e69@3c0e39 c41009@429574 9429d8@429877 fa5120@42a1bc ef8fdc@42e19d dde9b5@42e377 d8737b@455085 402d8a@4550af c52de5@455c19 19eb66@455e25 849a2a@455f2d a5ac72@456455 82b97a@45fc8d 1b3e65@47d542 392bc8@47d5b6 61b964@481ad0 56fe86@51edeb 882075@551a7c d9e56d@55c71e a568bb@56072b 9e67f7@562e84 0ac4d4@56b080 670296@56b5c3 9a33de@56cd4d 98da79@56ce01 1341fb@56deb7 832297@5a6304

**16 Menus and HUD, of the 459:** df659a@608c 871789@23a0b d2bb00@257a8 b4aa23@25d92 739445@260c2 2b455c@3723c 99a428@5cfc6 4af5a0@60570 307533@60a7d 96c12e@60b40 43a50d@60b89 c13a81@a5a3e 7cb6ef@1120ae 4c9b3c@12fa24 52e1f4@12fb4c 1c1917@1337ec 8a9bf7@134567 3e972b@13458c c9f105@147c8f 550395@147fe7 c377a3@15897c fac2b2@158c7c 6dc81f@158d59 0104f9@159068 8e437d@15950b d273be@159a44 ff7b1c@16fa3e caaf32@16fe6d 1f303f@185ce5 a88228@1a6325 0fc28f@1abb13 76eea9@1cca17 2a16ff@1ce05b a759c2@22a4c8 a02f41@23d751 07df4f@23f001 088892@241f8c 98d36a@241fa4 320b5c@250e39 2489e3@2577a7 3cbb99@258965 019f3a@25c03a be5766@263c9b 68d087@264b9b 5ffe53@264cb0 3c385b@264f5b 7510f2@28562d 41f4fe@288d14 3cc506@288eca c893ee@2954bb 2813c5@2aab67 4ed7af@2ab333 78429c@2ab401 4200c4@2ab487 966ee1@2ab536 ebbb7c@2ab762 f078df@2ad1e7 079587@2ad350 4f25f9@2b18ca 8984a4@2b224f 11992c@2b2774 3c4cdc@2b2863 871401@2b2b08 6ade34@2b55b9 39abf5@2b7073 5e11bf@2b70cc b67e7e@2b7362 9670d8@2b738a 92cd38@2b7979 2d59dc@2b79c5 3c8d90@2b7b15 12a8a9@2b8097 a4e118@2b87d6 549e16@2b8cf8 d69abd@2b8d4b f13306@2b91e8 3d9433@2b92cc e8f993@2b99c1 151710@2ba415 42ac78@2dcdd0 a75e17@2dd79b d3c647@2ddbbf 148a6e@2df873 f71378@2e440d 63ffb5@2e4d50 816707@2fef30 a2f4b6@2ffc73 5414d3@2ffcd3 11ea24@2ffd67 9f9b04@300f54 423618@3012fd 364395@301578 48c870@3019c5 b7608b@302298 6459e0@30450d 30a2be@305196 e36a0e@3076f3 331ef1@39b65c ff7b02@39bfd4 469b12@39cf39 9b5671@3ab726 8ae492@3bd502 e31f47@3bf089 0b39bd@3c4c92 9e8a8b@3c4d5b 85e9eb@3c4d7f 5b4742@3c4e77 36cb0d@42786f 8a7e65@429674 19ad21@42d2d9 9aea52@42d429 b5e412@42e054 5d7fc1@42e14a 7c8bf6@45662e 30522e@457474 bc955b@4576cc 51aad6@45f489 813e0b@460e10 5ddbf0@47fe94 a4b4c7@518c95 ede903@53a1a4 5c31f4@554418 b5e33e@554ea3 44ed62@556265 178d28@5563b3 f140c5@556d8a de33aa@556e81 9653eb@556ed4 cb5fe1@55c6b4 60d1a6@55f40d 1016f7@5605dd 10b3a1@562e58 a9c619@5671cf df2b13@5686f6 eb91f9@569b6b 4a792b@56cb41 78e23f@56e36a 5ba659@595ef0 268347@5a6299

**17 Sound, of the 440:** 9e5328@16add1

**17 Sound, of the 459:** 35970c@c7087 51a1ad@2b161b c8db54@47bd92

**18 Only for content 1.06 brought, of the 440:** 0d91c5@3e11 f7613d@7d75 dd818a@3f5ab 0916f0@40554 7629b7@40759 c417c7@de651 e9e128@13143f 74bf63@131468 2b573b@131611 56cd5c@1337a8 b5cb86@135962 059b6b@13f54b 6b6272@13f7d7 fed113@14799c d887a5@147c1b 054b49@14855a 8c498c@1493ec 602d12@149479 576070@153922 92fe93@153a14 15683c@15d466 2e9c18@169241 130c03@16aef7 9b3c13@16c7aa 32bc3b@1adc15 ccf630@1ae75f 51874e@1bd3d8 bdef8d@1debb1 bb09ec@1defec 809b01@1df490 3dfb25@1df6ac cdd437@1df9dd c898e5@206bba b58ab0@23fcd3 12fc19@24ecab 8756de@25001a 1a1af3@256126 18ce41@25ac74 5893b5@25ae24 35449e@25ae8d 3bbab7@25ca53 0cd8ae@25d174 5e2499@264f0c 337e98@2658a6 4dac76@26599c 5e6e88@265a32 37dadd@265c3d 1f0728@297ca9 aa050d@297de5 0f33e1@299813 3309e1@2a2e84 7521c7@2a4ca0 4454c5@2a4d4c 5d988a@2fe813 efe0cf@455232 3511c1@45529a bcdd13@455638 5acaf3@4556bf 4c6d82@455cf2 78a369@455d3f 8dc324@455dbe b488f1@4564f1 a9018a@456556 8aa7cc@456f16 dd9d9a@4581ad 0e5678@4590a1 6951cd@459150 5b7afc@551514 405edc@55522a efe818@556ca5 819819@556d0f 82f06b@557e23 7f6ede@559a33 06063e@55de3a c93da7@562a18 f600b6@562b1b 83708f@563cc3 88a0bf@563d4c 8dd5a1@566e40 c69089@5670f9 801907@56727c

**18 Only for content 1.06 brought, of the 459:** bb33bd@3bf1 844090@3eda ed10a5@762d ddb842@25640 35ab2a@99d72 c0a71f@133f55 6d246f@1465a0 1a1d5f@14a9dd acdb0c@150414 34143a@154e0b 7f94f9@16a62e 33d4d9@16c7ef 41739b@16da4a 896935@1dcaaf cc4cf5@250278 ea4536@256159 9cec8c@256851 307a38@25ad1a ee96d4@25ad7a e731ea@2656e1 c5add1@302391 6a8d95@455d74 585c6b@455e01 dfb2c2@456864 d175d8@457512 29a36a@51e591 a4f512@556d69 fce1c9@56529a 94f99d@5721e1 ee66af@5a6388
