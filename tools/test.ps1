<#
.SYNOPSIS
The one pre-commit validation command: runs every headless suite, shows compact progress and ends with one result and the
path of the complete log. No game, launcher window, controller, audio device, network or production service is used.

.DESCRIPTION
Every suite runs even after one fails; the exit code is non-zero when any suite failed or a script or dependency (the
project .venv Python, Node.js with npm, the prepared game builds) is missing.

Each run writes build\logs\validation\run_NNN (never versioned, never deleted): validation.log is the whole run in one
file to share (system, commit, every suite with its full output, failures, skipped parts, timing), summary.txt the short
version, summary.json the same for tools, and suites\ one log for each suite. build\logs\validation\latest is a copy of the
last run that ended. Passwords, tokens, keys, personal folders and names are removed before anything is written.

The C++ suites run test binaries that ninja has just confirmed current. Before the first suite, ninja plans the selected
test targets (and the libraries they link, never the game executable), builds the missing or out-of-date ones
incrementally, and plans again: a target that still is not current fails its suite and its old binary is not run. A
failed build is one failure with ninja's output in the log. A C++ suite is never NOT RUN: NOT RUN is only for optional
parts (an absent Windows PowerShell or PowerShell 7, the release artifacts without -Release), does not fail the run, and the last lines count them.

A terminal gets one area that is redrawn in place: the stage, the running suite, the suites done, the time and the ETA from
the local timing history (build\test-history\timings.json, never versioned; --:-- without history). Redirected output and
CI get a plain line every 30 seconds instead. ALN_TEST_ANIMATE=1 or 0 forces the choice.

The suites of the build and test scripts run once in Windows PowerShell 5.1 and once in PowerShell 7, whichever one starts
this script; the other script suites run in the interpreter that started it. Names and reports say which one ran each.

Local co-op (one to four controllers) runs on virtual SDL gamepads, online rooms of two to four players on a loopback
development lobby with modelled peers, the launcher's Accept and play on the launcher's own online client. Real
gameplay, real controllers, real network play and the visuals are still tested by hand.

The git state is never changed: the checks only read it, and the run fails if a suite leaves the tree different.

.PARAMETER Build
Builds every selected test target with ninja, current or not (still incremental), and fetches the video core
dependencies in gpu\deps.txt, and the Node.js of the Linux suites in UbuntuBuild (for this project only), when they are
missing. This is the only mode that uses the network.

.PARAMETER NoBuild
Compiles nothing: a test binary that is missing, older than its sources or cannot be trusted fails its suite.

.PARAMETER BuildDir
Build folder of the C++ test binaries; default build\cmake\clang64 (tools\build.ps1 configures it). Without it the C++
suites fail.

.PARAMETER Packages
Folder with the player's real .pkg files (read only; also ALN_TEST_PACKAGES). Without it, Install game and Install
update run on synthetic packages only and the summary says so. A .pkg in game\ is used when this is not given.

.PARAMETER DlcPackages
Read-only folder with the player's real European DLC packages (also ALN_TEST_DLC_PACKAGES). Without it, the DLC
installer runs synthetic tests only and reports the real-package portion as skipped. This is separate from Packages.

.PARAMETER SkipGameData
Runs without the prepared game builds in game\prepared (the suites that read them skip those parts; the summary says so).

.PARAMETER Detail
Shows the output of every suite while it runs, and the timing report, in the terminal too; -Verbose does the same.

.PARAMETER List
Lists the suites by section and exits; nothing is built, run or logged.

.PARAMETER Filter
Runs only the suites whose section, name or description contains this text. The run is marked as partial.
The whole name of a bug report or of a group of them that tools\bugreports.json registers (-Filter ALN-G88X4L, -Filter
BugReports01) runs its suites on Windows and Linux, with the rules of -Issue. -Filter WorkerFinal is everything of the lobby
Worker and of the programs that talk to it, before a deploy. -Filter CharacterIntegrityRecovery is about the characters
version 0.3.0 marked as modified, -Filter CharacterIntegrityAmnesty about their one recovery. -Filter Release040 is what
version 0.4.0 has to pass before it is packaged. -Filter Release040Parity is what changed since 0.3.0 in the three game
builds on both platforms; there a suite also has to say it read each of the builds it is for. -Filter Release040FinalReview is
what the last review before the packages changed, with the suites Linux had never run. -Filter Release040LinuxFix is what
the full Linux run left open: its Python suites, the video clock, the two league suites and the Linux scripts.

.PARAMETER Issue
Runs only the suites tools\issues.json registers for this issue number, on Windows and as native programs in the WSL
distribution UbuntuBuild, and builds only their targets on both. The run passes only when every suite passed on both and
every counter-proof (a copy of the fixed code with one mistake) was noticed by a check the code itself passes; without
Linux it is not validated and fails.
Several numbers, in any order (-Issue 25,11,23), run in one go: a suite two issues need runs and counts once, and each
issue has its own result, which only its own suites decide.
Works with -List, -Build, -NoBuild, -Jobs and -Detail; not with -Filter or -Release.

.PARAMETER Jobs
Limits the ninja workers used to build the test targets (ninja -j); 0, the default, leaves it to ninja.

.PARAMETER Release
Also checks the release artifacts of the CMakeLists.txt version in dist\ (tools\package-release.ps1 makes them): the
Windows folder again with tools\package.ps1 -VerifyOnly, the ZIP against that folder, both .sha256 files and the
AppImage's header.
#>
[CmdletBinding()]
param(
    [string]$Packages = $env:ALN_TEST_PACKAGES,
    [string]$DlcPackages = $env:ALN_TEST_DLC_PACKAGES,
    [switch]$SkipGameData,
    [switch]$Detail,
    [switch]$List,
    [string]$Filter = '',
    [string[]]$Issue,
    [switch]$Release,
    [switch]$Build,
    [switch]$NoBuild,
    [string]$BuildDir = '',
    [ValidateRange(0, 32)]
    [int]$Jobs = 0
)

. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_progress.ps1')
. (Join-Path $PSScriptRoot '_test_history.ps1')
. (Join-Path $PSScriptRoot '_git_paths.ps1')
. (Join-Path $PSScriptRoot '_validation.ps1')
. (Join-Path $PSScriptRoot '_powershell.ps1')
. (Join-Path $PSScriptRoot '_issues.ps1')
. (Join-Path $PSScriptRoot '_linux_tests.ps1')
. (Join-Path $PSScriptRoot 'release-inputs.ps1')
$clock = [System.Diagnostics.Stopwatch]::StartNew()
$showDetail = $Detail -or $VerbosePreference -eq 'Continue'
$VerbosePreference = 'SilentlyContinue'
if ($Build -and $NoBuild) { Stop-Tool '-Build and -NoBuild cannot be used together.' }
$registered = $null
$reportName = ''
$issueNumbers = @()
if ($PSBoundParameters.ContainsKey('Issue')) {
    if ($Filter -or $Release) { Stop-Tool '-Issue already names its suites: it cannot be used together with -Filter or -Release.' }
    try {
        $issueNumbers = @(ConvertTo-IssueNumbers $Issue)
        $registered = Get-RegisteredIssues (Join-Path $PSScriptRoot 'issues.json') $issueNumbers
    } catch { Stop-Tool $_.Exception.Message }
} elseif ($Filter) {
    try { $registered = Get-RegisteredReport (Join-Path $PSScriptRoot 'bugreports.json') $Filter } catch { Stop-Tool $_.Exception.Message }
    if ($registered) { $reportName = $Filter = $registered.Name }
    if ($reportName -and $Release) { Stop-Tool "-Filter $reportName already names its suites: it cannot be used together with -Release." }
}
$root = $script:RepoRoot
$buildDir = if (-not $BuildDir) { Join-Path $root 'build\cmake\clang64' } elseif ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $root $BuildDir }
$binDir = Join-Path $buildDir 'bin'
$shells = Find-PowerShells
$hostShell = $shells.Current
$gameBuilds = 'CUSA00062-1.00', 'CUSA00062-1.06', 'CUSA04430-1.00'

# ---------------------------------------------------------------------------------------------------------------------
# The suites
# ---------------------------------------------------------------------------------------------------------------------
$suites = New-Object System.Collections.Generic.List[object]
function Add-Suite([string]$Section, [string]$Kind, [string]$Name, [string]$Description, [hashtable]$Options = @{}) {
    $label = $Options['Label']
    $Options['HistoryName'] = "$Name$label"
    if ($Kind -eq 'script') {
        $Options['HistoryName'] += $Options['Host'].HistoryLabel
        $Options['Label'] = "$label ($($Options['Host'].Label))"
    }
    $suites.Add([pscustomobject]@{ Section = $Section; Kind = $Kind; Name = $Name; Description = $Description; Options = $Options })
}
$notRunSuites = New-Object System.Collections.Generic.List[object]
function Add-NotRun([string]$Section, [string]$Name, [string]$Reason) {
    $notRunSuites.Add([pscustomobject]@{ Section = $Section; Name = $Name; Reason = $Reason })
}
function Add-ShellSuites([string]$Section, [string]$Name, [string]$Description, [string]$Tag = '') {
    $text = "$Tag$Description"
    foreach ($shell in $shells.All) {
        Add-Suite $Section 'script' $Name $text @{ Host = $shell }
        $text = "${Tag}the same under PowerShell 7"
    }
}
function Add-MissingShells([string]$Section, [string]$What) {
    foreach ($missing in $shells.Missing) {
        $hint = if ($shells.Rejected -contains $missing) { ' was found but does not work: it did not start, answer in time or report that version' } elseif ($missing -eq 'PowerShell 7') { ' (pwsh) is not installed: winget install Microsoft.PowerShell' } else { ' (powershell.exe) was not found' }
        Add-NotRun $Section "$What under $missing" "$missing$hint"
    }
}
function Add-Exes([string]$Section, [object[]]$Rows) { foreach ($row in $Rows) { Add-Suite $Section 'exe' $row[0] $row[1] @{ MinChecks = $(if ($row.Count -gt 2) { $row[2] } else { 0 }) } } }

$s = 'Build and parity'
Add-Suite $s 'check' 'prepared game builds' 'game\prepared holds the three supported builds the static suites read' @{ Run = 'Test-GameData' }
Add-Suite $s 'python' 'tests\game_profile_tests.py' 'build fingerprints, regions, complete package alias, save and online identity: launcher and script tables agree'
Add-Suite $s 'python' 'tests\feature_parity_tests.py' 'feature matrix of the four builds against patch tables, DLC policy, tests and docs; Local co-op only where it exists; ALN-FPS-UI: the Frame rate choices are exactly the presentation modes'
$cheatParityArgs = @('--platform', 'Windows')
if ($SkipGameData) { $cheatParityArgs += '--skip-game-data' }
Add-Suite $s 'python' 'tests\cheat_parity_tests.py' 'permanent cheat parity: discovers every Cheat and Action row from src/aln_cheats.h, every script site from src/script_hook.cpp, requires a mapped hook in all three supported builds, the launcher/session/menu and handler tests for every row, all multiplier choices, the No Clip LB + RB and Home ground reset with its debounce, probe, height/marker, missing-ground, Movement Speed, Stealth and Visual Diagnostics cases, the four implemented DLC configurations, both platform gates, and the prepared executable fingerprints; a newly registered cheat or a missing game build fails by name' @{ Args = $cheatParityArgs }
$patchSiteArgs = if ($SkipGameData) { @('--allow-missing-data') } else { @('--require-data') }
Add-Suite $s 'python' 'tests\patch_site_tests.py' 'patch sites, byte fingerprints and overlap against the real executables and stream.dat (a missing prepared build is UNAVAILABLE GAME DATA and fails unless -SkipGameData); ALN-NOCLIP: free movement''s fall_through branch and its 10 unit teleport in 1.06 and KR only (K7M3V); No Clip''s two toggle branches, the five instructions from right after the toggle branch to the free-movement block''s own wallhack test (reserve, getv wallhack, true, eq, jt into the block), marker store and ground probe branch sit in each build''s player wallhack handler (the branch after its one layer-20 raycast_instant, whose hit path places the character and whose no-ground path places nothing) and rigidbody_set_transform, whose placement request the snapshot reads, is the registered native with the request layout in each build; the game''s script loader pass (its 64 instruction lengths and in-place rewrite of intrinsic native calls) is the one the trap installation walks with; DLC: the 1.06 executable imports sceAppContentGetAddcontInfo, its add-on label table is exactly the catalog''s 18 add-ons and its scripts hold the entitlement natives and add-on content, while 1.00 and ASIA/KR have none of them; Add 10 Ability Points: the unused point count reads the talent point resources and returns max(0, total) on every path; Issue #5: the Issue5Diag stepper, hook, state object and its upd/skip debug text in every build; ALN-AWMHBY: the frame update''s timing object (default max frame skip 4, its getter and setter, SetFps storing 1 / fps and setting the display rate, the startup rate and engine_set_max_frame_skip on the same object) and the scripts'' rate changes in stream.dat (29.97 at mission start and an accepted invitation, 59.94 at startup, front end and loading, each with max frame skip 0 except the invitation path) in every build' @{ Args = $patchSiteArgs }
Add-Exes $s @(, @('aln-image-format-tests', 'boot image and content profile contract'))
$scriptTests = 'build_script_tests.ps1', 'build_log_tests.ps1', 'angle_dependency_tests.ps1', 'worker_script_tests.ps1'
foreach ($name in $scriptTests) { Add-ShellSuites $s "tests\$name" 'build script, log, ANGLE dependency and tools\worker.ps1 contracts (stand-in commands: worker.ps1 DryRun, folder, arguments, exit codes, missing configuration, entry point or Wrangler; no network, no deploy)' }
Add-MissingShells $s 'build script tests'
$runnerTests = [ordered]@{
    'tests\progress_tests.ps1' = 'progress area at every width, terminal selection, ETA, ninja steps, timing history and regressions, on simulated time'
    'tests\validation_tests.ps1' = 'reports and sanitising, and this script on a copied tree with synthetic suites: pass, failure, timeout, interruption, failed build'
    'tests\issue_selection_tests.ps1' = '-Issue: the registry (unknown, empty, repeated, damaged), and this script on a copied tree with stand-in programs, ninja and WSL: exactly the registered suites on Windows and Linux, one report, stale, missing and failed builds, failures of each platform, surviving counter-proofs, Linux unavailable, several issues in any order with shared and exclusive failures, -List, -Build, -NoBuild and -Filter'
}
foreach ($name in $runnerTests.Keys) { Add-ShellSuites $s $name $runnerTests[$name] 'ValidationRunner: ' }
Add-MissingShells $s 'runner tests'

$s = 'Core runtime'
Add-Exes $s @(
    , @('aln-log-tests', 'log with closed standard streams; ALN-YB9NZA: a crash dump keeps its log number taken')
    , @('aln-module-history-tests', 'crash report: module history, call sites, startup phase')
    , @('aln-crash-guard-tests', 'crash reporting in isolated crashing child processes; ALN-XXJJ7R: a STOP ends through the crash report with a minidump, or with its status when no guard is installed; ALN-VUK9PE: the thread-naming exception (MS_VC_EXCEPTION) is never treated as a crash; a crash before any startup stage still leaves its report and minidump; startup checkpoints are bounded lines, concurrent callers included, and the crash report names the last one')
    , @('aln-rtc-tests', 'libSceRtc through the import resolver; ALN-P8JPZ8: the clocks the game seeds its random generators from (time, TSC, process time, RTC tick) are the host clocks and advance')
    , @('aln-ime-keyboard-tests', 'libSceIme keyboard through the import resolver')
    , @('aln-json2-tests', 'libSceJson2 through the import resolver')
    , @('aln-guest-wait-chain-tests', 'ALN-EXMWMN: the report''s render script freeze on the production guest threads and semaphores, created in the game''s order (main waits on 3 for the dispatcher, the dispatcher on 5 for job completions, idle workers on 1): the snapshot names each link, a worker stuck in a GPU memory read fault with its address and duration, or running guest code for how long since its last recorded wait, semaphores with how long the first waiter waited and their last signal and acquire; frames resume and leave no mark; 260 finished save threads never push the oldest live thread out and are one summary line with joined and unjoined counts; semaphore contract: wrong ID, invalid counts, poll, timeout, FIFO waiters, 4x2000 concurrent signals and waits without a lost wakeup, a cancelled waiter leaves the queue without taking a token, cancel and delete release waiters with their errors; the fault mark nests and is ignored while waits are untracked', 60)
    , @('aln-thread-cancel-tests', 'thread cancellation: deferred to the next cancellation point (join, condition, semaphore, event flag, sleep), never a fatal stop; invalid, finished, host and busy threads; a detach during a join refused; detach after cancel runs the key destructor once; concurrent cancels; process exit with a cancellation pending; ALN-VECBNJ: a guest thread blocked in sceKernelWaitEqueue (served by the GPU library) is listed in event queue wait with its queue while it waits and no longer afterwards, other imports pass through unchanged; ALN-8EWF87: only an ETIMEDOUT with a non-zero timeout reaches the flip stall report, with the token taken before the wait; delivered events, other errors and waits without a timeout pass back untouched; ALN-EXMWMN: the same waits listed by the compacted thread list')
    , @('aln-avplayer-thread-tests', 'AvPlayer thread join; ALN-GNXP8B: a controller Buffering transition raced by the game''s Stop is dropped silently instead of logging Stop -> Buffering')
    , @('aln-video-frame-tests', 'ALN-VUK9PE: decoded video frames land at the 64-byte pitch whatever the decoder''s row size, and the rows below the picture repeat its last row (shadPS4 #4525 green video)')
    , @('aln-runtime-overlay-tests', 'guest file overlay')
    , @('aln-sdl-compat-tests', 'SDL compatibility: Proton/Wine HIDAPI default and its place before SDL gamepad init; user gamecontrollerdb.txt path beside the settings file (Windows and Linux separators, no directory, null, empty, small buffers); unmapped joystick log line (name, GUID, VID:PID, no serial or path) and its bounded once-per-connection set (more joysticks than it holds are never reported again on every scan; a failed joystick list forgets nothing); the runtime never guesses or overwrites a mapping and loads the file once before the first gamepad enumeration')
    , @('aln-trophy-tests', 'trophies; ALN-VUK9PE: contexts create, register and unlock without trophy data or a trophy key (the upstream #4498 regression that lost XP and gear)')
    , @('aln-incident-tests', 'bug reports and incident report; FIX-A9C382: only the newest 8 KiB of PadTrace lines kept in a report; ALN-U3T5UQ: the report names the build the selected log''s session ran; ALN-YB9NZA: crash detection by exact dump, Attach crash report, name, path and size checks; second dumps (_K) of a session, whole minidumps only (a real dbghelp dump, truncated or unfinished ones refused), a dump changed after its check is never announced or read, a device loss named by the log without any dump, launcher and shutdown crashes; gamepad mapping and unmapped joystick lines stay readable with paths and owner names scrubbed; developer replies told apart from status changes (notice, which report opens first, kept seen after a restart, older history files), a send that ends on another page still reaches My reports; Lote 11: Awaiting player test and its Yes/No answer bound to the request revision (new request asks again, an old answer never counts, the service record after a lost reply, Fixed ends the question), feedback wire and every outcome (stale, already answered, deleted, old Worker, unreachable), reports deleted online keep their last state and are not checked again automatically, two new replies shown one after the other, older history files without answers, Send a new report rescans the logs; R11H8M: bug_reports.json opened and saved by the real My reports code from before Awaiting player test (byte-identical copy of 3a255ef) keeps every report and receipt in every state, this launcher gets the real status back without a false update, damaged files set aside by both; ALN-GNXP8B: the last whole Capture Visual Diagnostics block of the log goes in front of the clipped end (scrubbed, once, unfinished and oversized blocks skipped, a block across the scan''s chunk boundary found), the test folder removed only under its own temp prefix; ALN-E4B791: the last capture and the last session summary both kept in front of a clipped log, newest of each, never repeated; ALN-E6B429: 128 KiB reports (64 KiB kept for a lobby from before 0.2.2, retried once on its too_large), the log''s start in front of its end, the Visual Diagnostics timeline of a 2 h run with an anomaly halfway (scrubbed, whole records, interrupted and cut-off sessions said), a missing timeline said, reports without diagnostics unchanged; ALN-4D9E72: timeline records and PERFORMANCE INCIDENT blocks read from the whole log (no sidecar file), the first, the last and severe incidents whole, others by their first line, run totals, stutters and transitions, a block cut off by a crash kept, performance incidents without Visual Diagnostics, the log start stopping before diagnostic records, the tail without the records the sections hold, every section at its largest within 128 KiB, frame of escaped and UTF-8 text within the lobby''s limit; ALN-7B3E91: ongoing stall lines, aggregated incidents and the last periodic totals of a run that crashed, kept once; exact 64 KiB and 128 KiB payloads one byte below, at and above both limits through the production builder and its legacy fallback (whole lines, valid UTF-8 multibyte at the cut, JSON escaping and the serialized request separate from the log byte limit, no silent truncation), startup and hardware lines, performance incidents, F3 problem markers, automatic resource and indirect samples, session markers and summaries, device loss and the recent tail retained from a long session once each')
    , @('aln-paths-tests', 'data folder beside the program (Linux: beside the AppImage, XDG fallback); ALN-ISSUE15: unchanged without RecompLauncher')
)

$s = 'Memory'
Add-Exes $s @(
    , @('aln-memory-windows-tests', 'Windows guest memory: SEC_RESERVE, commit, 1455 fallback, aliases, protections, GPU tracking, rollback, multi-process', 200)
    , @('aln-windows-hardening-tests', 'Windows hardening: SRT walker code written through a read-write view and run from a read-execute view of the same pages (never both, fault patches through the writable alias, Xbyak''s own RWX buffer no longer used), the walker views are made with the guest memory''s section calls, the game takes the current directory out of the DLL search path and the update helper loads later DLLs from System32 only, the game''s manifest declares asInvoker, stack protection in the Windows build')
)

$s = 'Graphics patches'
Add-Exes $s @(
    , @('aln-resolution-patch-tests', 'render resolution, aspect and frame rate patches per build; ALN-AWMHBY: Gameplay frame rate 30 (Original, the default) leaves engine_set_fps as the game has it, only 60 writes the no-op, both refuse a binding that is not the build''s, only exactly 60 is Enhanced; ALN-FPS-UI: the game start patch the Frame rate choices drive is unchanged')
    , @('aln-tiling-tests', 'GPU tiling')
    , @('aln-texel-readback-tests', 'Country map selection: which 4-byte DMA sources are read from a render target image, buffer write ordering, and the texel behind each tiled address the game computes (all render sizes)')
    , @('aln-gds-lane-offset-tests', 'GPU GDS lane offset')
    , @('aln-shader-interface-tests', 'ALN-VUK9PE: the fragment shader reads NVIDIA-emulated clip distances only when its input stage writes them; geometry and tessellation pipelines keep their input locations; pipelines without a pixel shader decide from their own registers, not the previous draw')
    , @('aln-buffer-arena-tests','ALN-4KPCU7: sparse buffer arenas never outgrow the driver buffer limit under the report''s 1 GiB pages, residency reaches every aliasing arena, barriers seen across aliasing arenas, a timeline payload past every submission is a device loss; Issue #9: a full device memory moves a new resident range to another memory type the arena accepts, and still fails once nothing fits, logging the type used and the one requested; without sparse buffers (or with ALN_FORCE_NON_SPARSE_ARENAS, any non-empty value but exactly 0, read through the production helper): arena mode per device, queue and variable, one fully resident implementation for the forced and the unsupported reason, their startup lines with the arena size; sparse layout unchanged, fully resident pages within the driver buffer and allocation limits, impossible limits refused, one arena reused, arenas spanned by a request migrated with every resident range copied (holes not), BDA entries at the new arena, old arenas retired after publication and only later destroyed, stale and nested bindings followed, readback across unowned pages and several arenas, top of the address space, no sparse binds or backing; a tiled texture upload whose source arena migrated during the detile wait reads the current arena at the same guest offset; indirect draws emit their vertex and index binds once, after the argument lookup that can submit or migrate, and before the draw; TileImage write footprints from the real image layouts (pitched rows, mips, layers, block compression, tiled padding, past the texel buffer and, for small block-compressed array mips, past the image), and after a migration before or during it, or A to B to C, the current arena matches the run without a migration byte for byte; ALN-LFSFCL/ALN-GJD59K: a sparse backing request finding device memory full tries every accepted memory type, then waits once per submission for completed resources and retries, then splits into power-of-two pieces down to a bounded floor; a failure releases every placed piece and is reported (types, attempts, backing, images, ticks, heaps) before a labelled assertion; other Vulkan errors are never retried; pieces bind to the right ranges and offsets')
    , @('aln-gpu-readback-tests', 'ALN-SRRNAQ: a buffer readback records the copies of every arena run, waits for the GPU once and only then writes guest memory and clears the GPU-modified pages it read (one run, several fully resident arenas, runs without GPU data neither copied nor cleared, nothing requested or waited without GPU data, repeated and overlapping requests, a migration recorded during the wait, one 64-byte aligned staging allocation per readback); early submission after a readback wait of at least 0.5 ms in this guest submission, repeated bounded flushes within one armed guest submission, at 8 commands and 0.5 ms of recording, no empty submission and at most 32 flushes per guest submission, at the end of every recorded draw and dispatch after the hand-off to the recording thread, switchable by a toggle bit; consecutive GPU ranges of a readback share one copy and its staging padding, aligned ones too, while equal in-arena offsets in different runs never join (each copy reads one arena); the GPU buffer readbacks line (requests by cause, GPU waits with total, maximum, average and how many blocked, KiB, requests without GPU data, batched waits, full overwrites, early submissions; window and session maxima, exact under concurrent waits, window closed, quiet minutes skipped); the CLANG64 include-order fix kept; ALN-GNXP8B: rasterizer with the visual-effects hooks; diagnostics read the GPU-written indirect arguments and small images once at capture end, never writing guest memory; ALN-ZD2B4D: armed heavy scenes sample the early-submit clock at MinCommands cadence and stop after the flush cap; ALN-XALW6H: early submissions spend at most a quarter of the readback wait they are expected to shorten (a CPU-bound heavy scene with short waits gets a few flushes a frame, long waits keep the cap, the flush time measured and the budget reset per guest submission), the flush time and the guest submissions held at the budget in the readbacks line')
    , @('aln-perf-monitor-tests', 'ALN-4D9E72: automatic performance incidents, always on, simulated clocks: target from the game''s flip rate (60 and 30 FPS, a 30 FPS game at 60 Hz no drop, runtime changes settle), warning 15% and severe 30% below target in 250 ms and 1 s windows (60 to 50, 45, 30, 15 FPS; drops hidden by 60 s and 10 s averages), single 35/50 ms stutters aggregated, 100/250/500 ms stalls, a stall seen while no frame comes, loading (GPU command thread idle) and expected pauses (video, unfocused, minimized, closing) apart, the 5 s before and after with recovery and hysteresis, overlapping drops merged, 100 repeated incidents bounded, severe ones kept whole, 10 min at 40 FPS covered by merged rows, game close during an incident written INCOMPLETE, attribution from measured waits, 2 h log size, overhead and no GPU wait or file access; ALN-7B3E91: every slow frame (35, 50, 75 ms) with its 5 s before and after and its own costs, stutters 2 s apart merged, 60 to 45 FPS for 250 ms, 500 ms and 1 s caught by the confirmed 250 ms warning, 60 to 30 FPS short and for 10 minutes, causes measured per thread (texture upload preparation with evictions and recreations, pipeline compilation on the GPU command thread, presentation slot waits with swapchain acquire, file reads and save data on the game threads as suspected relations, background compilation never the cause), gaps recorded while they last even with the GPU command thread idle and with no frame ever again, 250 severe incidents and past the one-line budget aggregated with times and causes, a slow log never blocking OnFrame nor losing frames; the GPU thread cycle count on each slow frame beside the coarse Windows thread timer; ALN-XALW6H: draw pipeline load line a minute (draw recording thread, Vulkan recording thread, waits for the draw recording thread, early submissions, readbacks, draws and GDS dispatches a frame, mission), shader profile of one draw in eight only while scenes are heavy and bounded, sampler table limits, incident costs for the draw pipeline threads, the mission the game announced; ALN-8JRN3K: GPU execution from timestamps (submissions overlapping on the queue counted once, idle gaps not, 36-bit counters across a wrap, segments charged to render passes, compute, GDS compute, copies and post-processing, a full query block charging the rest to its last label), category sampling only while an incident is open (one frame in eight, 48 an incident, 960 a session, restarted per incident), the bounded compute shader table, the report''s 24 FPS with readback and tick waits attributed to GPU execution when the GPU was busy for the frame and to serialization when it was mostly idle, GPUs without timestamps unchanged and said so, the GPU execution and memory and settings lines of an incident, the wiring (bracketed command buffers outside render passes, results read only for completed ticks, never waited for, marks where passes and dispatches already begin and end, the frame boundary before the frame''s flush)')
    , @('aln-visual-diag-tests', 'ALN-GNXP8B: visual-effects diagnostics: texture checks of one-page images compare every byte with what was uploaded (a change past the first 8x8 texels, content back to an older generation, unknown content never unchanged), the last uploaded bytes are kept for small CPU-sourced images and unchanged re-uploads are skipped while every copy path drops the record, the fingerprint is of the snapshot the upload reads (a guest write between the check and the snapshot cannot make an older generation look current), image formats named, reader shader stages, counters, GDS shader tally, lock-free history (order, wrap, concurrent writers), the Visual effects line a minute (quiet minutes skipped, window closed once), the F1 capture (begins at the next submission, one GDS sample per captured submission, history of the last 30 submissions, identical events counted once, block under 24 KiB with GDS values and totals first), startup line, production hooks, capture never changes rendering, markers shared with Bug Report; the session-only Visual Diagnostics toggle (start, capture and stop markers, refused overlapping captures, off during a capture and at game close, pass telemetry only while On, its line a minute), the indicator''s top-right placement under the frame counter at every supported resolution and aspect; ALN-E4B791: captures of 4 complete guest frames (flip boundaries on the GPU command thread, frames of many submissions, one GDS sample per frame, blank flips, frames without submissions, 10 s limit marked INCOMPLETE), the last 30 frames of history, texture recheck findings classified (stale with no upload, stale after upload, normal change already uploaded, not compared, missed invalidation caught, pending GPU update, unchanged re-upload), recurring textures ranked in a bounded table (address reuse, readers and writers only from bindings), indirect-argument producers (GDS copy-out verified, writer binding, unknown), independent sessions and their final summaries on Off and at game close, ring publication with lapping writers, prioritized blocks under 24 KiB with omissions by category; ALN-8C4E71: 128 frame summaries kept apart from the event ring (the last 30 always complete, a finished frame never shown unfinished, full, partial, summary-only, open and unavailable told apart), a 131072-event ring only while a session runs (grown and freed under concurrent writers with no torn events), a per-frame share whose overflow takes no ring position, texture findings and general-layout passes always kept, the alienation_264 workload (160 frames, busy frames x8) against the previous 8192-event ring, one-line frame rows and dependencies aggregated across frames; ALN-4D9E72: the timeline as VISUAL DIAGNOSTICS SESSION BEGIN/CHECKPOINT/ANOMALY/SESSION END lines in the run''s log (no separate file, no writer thread), readback waits and presentation waits as separate fields, frames before a session labelled before-diagnostics with their missing events not collected rather than lost; ALN-7B3E91: the present thread only queues timeline records, the monitor''s thread writes them; ALN-E6B429: the continuous session timeline (10 s checkpoints with interval counters, anomalies at once with first and last time, count and frames, recovered findings from their third time, a line of updates per checkpoint), simulated 10 s, 2 min, 20 min, 2 h and 10 h sessions with the alienation_264 workload (complete coverage, the halfway anomaly kept, file within its budget, report block within 40 KiB), compaction keeping starts, ends, confirmed findings and the newest 10 s, several sessions in one file, Off records nothing and frees the writer, failing and slow disks (one log line, overflow counted in the file), a crash mid-record, a real file in an isolated temp folder, capture expiry noted, overhead Off and On; targeted capture samples: start, capture and stop markers, GPU-read indirect argument values, GPU-read float4 table hashes compared with guest bytes and the upload generation, verified discrepancies only when the image is comparable, raw GDS counter and particle deltas, and an empty retained window told apart from a session without indirect work; F3-only workflow: the first press requests a detailed capture immediately, periodic one-frame samples follow every 10 s, detailed captures return every 60 s up to a bounded schedule, only confirmed stale findings trigger an extra capture at most every 2 s from a separate reserve, recovered invalidations do not consume the detailed budget, the second press writes the summary without a GPU wait, an off/on within 30 s writes a PROBLEM MARKER linked to the previous session and starts another detailed capture, and the recent automatic samples stay in the summary block used by Bug Report; the minidump crash regression: the diagnostic readback completion owns its request sizes and result vector, invalid or oversized copies are refused without reading, missing-image and unavailable-indirect lines are copied into the summary, more than 22 automatic captures keep working, and indirect arguments are read from the current arena with explicit unavailable reasons; diagnostic sampling uses only the existing resident arena lookup (never ObtainBuffer, sparse backing or BDA publication), and a small CPU-sourced image is uploaded from exactly one snapshot, taken where its draw is recorded: no retry, no earlier upload and no later read is substituted for that draw''s generation, and only that snapshot''s bytes are fingerprinted; ALN-GPU-A8F429: a capture names the vertex and pixel shaders of the first draw of each pass state next to the pass targets, identical entries counted once, every event kind named, and the rasterizer records them where a pass state begins')
    , @('aln-gpu-write-through-tests', 'ALN-SRRNAQ: a guest memcpy or memset replacing every GPU-modified page its fault would download (and reading none) skips the download and matches the fault path at once in guest bytes, arena bytes and page state (decision cases, randomized), partial pages, other GPU data in the window or a GPU-modified source keep the fault path, the hook installed whatever the experiment; ALN-ISSUE13: guest memcpy, memmove and memset into pages with GPU-modified data write their bytes and upload exactly those, byte for byte the same as the fault path once settled (whole page, 1 and 8 bytes, part of a page the GPU wrote, crossing pages, reused buffers, unmapped and remapped ranges, downloads before the next binding, GPU passes after the write, overlapping memmove, randomized sequences) with fewer downloads; the GPU thread, unmapped memory and copies reading GPU-modified data in the fault path''s download window keep the fault path; the comparison catches the GPU bytes a partial-page discard loses; off, the write fault handler is unchanged; the Issue #13 log line (write faults, GPU data downloads and their wait, write-throughs, bytes, fallbacks) once a minute in every session without ALN_FRAME_STATS, quiet minutes skipped; ALN-ISSUE5: downloads after read faults, downloads that waited for the GPU (one per scheduler.Finish) and their KiB, polled every vblank on the present thread, closing the window logs what no minute line covered (the report''s 51 s session), once, nothing when all was reported')
    , @('aln-gpu-write-through-settings-tests', 'GPU Performance (Experimental) removed: no launcher row, help text or managed setting, the Graphics page rows kept in order, a gpu_write_through line from an older settings file never turns GPU Write-Through on in the game (any value, missing file, Reset) and is removed on the next launcher save with the other lines kept, the startup line always printed, only the developer switch ALN_DEV_GPU_WRITE_THROUGH set to exactly 1 enables it, no in-game switch; ALN-GNXP8B: the Options menu with the capture row')
    , @('aln-pipeline-cache-tests', 'ALN-JBAVZY: the store state each run reports: the first run after installation cold (new store), later runs and restarts warm (store reused), a changed profile, another build, a corrupt or missing identity record each cold with its reason; persistent Vulkan pipeline cache hardening: sealed blobs reject truncated, empty, zero-filled, bit-flipped, trailing-garbage and old unsealed files and rebuild; corrupt vector counts, string lengths and reads past the end are skipped as corrupt data before any allocation; atomic writes keep the previous file on a failed write, replace it exactly otherwise, leave no temporary file, never share one between writers, and orphans are removed at open; the IO queue count stays exact under concurrent producers, the worker keeps the queue alive, Close drains for a bounded time; cache identity per game build and serialization layout, corrupt identity rebuilds, a driver change keeps the store; a refused warm-up pipeline is dropped and never fatal, a game pipeline gets one clean retry and a second refusal stays fatal, parallel warm-up failures select serial builds only for that GPU and driver, game builds go ahead of warm-up builds; driver pipeline binaries (graphics and compute) and their fallbacks are untouched; startup with pipeline binaries: background warm-up first, on demand when it cannot start or ALN_PIPELINE_ON_DEMAND is set to anything but empty or 0, the path without binaries and the concurrent-read guard unchanged; the startup order records pipelines used after an earlier snapshot (a mid-session save does not freeze the list); fast-start validated binary key index (hit without key query/compile, cold/stale/partial/zero-entry/corrupt/GPU/driver/build/schema/version invalidation, single-entry failure isolation, next-launch persistence), startup-priority ordering, on-demand disk shader restoration, claim-based duplicate avoidance and deterministic Drain shutdown during active warm-up, the warm-up reader pool split across the entry list with one stage table per reader, a stored permutation reused from any slot before translating it again; ALN-VECBNJ: unchanged by the pipeline build counters of the stall snapshot; ALN-ISSUE14: a warm restore that loads another specialization into the next slot never gives the draw that slot''s fetch data, SPIR-V hash or pipeline key, nor writes the draw''s permutation over it on disk (six warm sessions over one store; the replayed upstream choice gets it wrong)', 100)
    , @('aln-render-lifetime-tests','memory-pressure warnings (image over budget or in system memory, buffer over budget, arena backing) bounded to the first 16 and every 512th with its count, trace records and fatal lines unthrottled; ALN-GKAQG9: a sampler lives until the GPU finishes its last draw, bounded under a lagging GPU; an evicted sampler is retired through the scheduler and destroyed once, after the tick open at eviction, even when its draw landed in a later tick than its stamp, and nothing more while the GPU stalls; buffers retry only a budget refusal, once, over budget with their other flags kept, and images move on only for a full device memory without adding requirements; ALN-XXJJ7R: texture cache eviction stays bounded past pinned render targets and under critical pressure, LRU list whole under concurrent touch and free, frame image budget fallback, suboptimal images presented; ALN-MKL8FP: with the report''s thresholds every pressured pass reaches idle images past a pinned prefix larger than its budget, and the cache shrinks; Issue #9: on a 6 GB card at 3360x1440 the cache stays under the device budget with critical passes evicting past forty pinned render targets; ALN-7E2Z9T: eviction decisions unchanged for every flag and tiling combination (only clean GPU-written images are downloadable, tiled ones stay), each evicted image classified by what rebuilds it (guest memory, GPU buffers, CPU overwrite, dropped GPU-only content, written back), re-created images found among the last 256 evicted, and the report''s 1035 s of pressure summarized in one exact line a minute that keeps every eviction and fits the bug report''s 64 KiB log tail; ALN-ISSUE14: the production GC thresholds for 2, 4, 6, 8 and 12 GiB heaps and both Issue #14 logs (1536/3072 and 1829/3658 MiB), the pressure mark raised by the driver usage eviction cannot free, never past the 1 GiB spacing or the critical mark, the Windows log''s working set no longer evicted and created again, the Linux log''s streaming kept under the startup budget, budget now in the summary line; SRT walkers restored from a warm shader cache before any is compiled are fault-handled (patched to read zero) like compiled ones; ALN-LFSFCL/ALN-GJD59K: texture GC marks never above 90/75 percent of the driver''s current budget (the reports'' 2800 MiB budget under a 3072 MiB critical mark), a 6000-tick run of the reports'' machine stays under the live budget only with them, a recovery pass after device memory was full evicts every unpinned image old enough, the summary names sparse backing and recovery passes; ALN-GNXP8B: texture cache with the whole-image uploaded-content check and a non-pressured GC pass waiting 120 ticks and stopping below its trigger; ALN-FUXVLG: effective usage subtracts pending deferred releases, GC schedules against adjusted limits with idle backoff and cooldown while recovery and budget-exhausted passes run immediately, sustained critical pressure on a 4 GiB budget (2606/3072 MiB) keeps the hot working set resident without 16-tick thrashing while streaming and shrinking live budgets stay bounded and GPU-written resources stay intact; ALN-ZD2B4D: GcIdleFloor eliminates below-pressure GC churn on <=8 GiB budgets while keeping streaming bounded; ALN-9GRNM5: an image view type is served only by an image Vulkan allows it on (a 3D view never by a 2D image, also for a single texel; a 2D view of a volume stays), and a remembered FindImage result is named by slot and uid so a freed slot handed to another image is never served again, over repeated allocation, destruction and reuse; ALN-9GRNM5: a view is accepted only with the image dimension, 2D-view-compatible create flag, image2DViewOf3D and sampler2DViewOf3D, mip range and layer or depth range Vulkan requires (a 2D array view of a volume never), and a 2D array and a volume of equal slice layout alias in both directions with the copy layers Vulkan requires, anything else does not; FLICKER-C8F261: a texture binding path (the helper thread, the cached descriptor set, UpdateImage) takes an image as current only when it is clean, tracked, touched and, for a table the guest rewrites without faults, verified by content in this GC period, the previous predicate of the helper and set paths returning true without that check; images inside one shared page are rechecked whole; ALN-8JRN3K: discrete GPUs'' texture GC marks follow the driver''s live budget both ways without a second 1/8 reserve (the report''s 2722/3072 MiB startup marks reproduced, 3185/3413 MiB live under 4267 MiB), still within 75/90 percent of it, unchanged without a reported budget, rising over the startup marks by at most that reserve for 2 to 24 GiB budgets; the report''s working set beside 1784 MiB of buffers and other images with ten pinned 3440x1440 render targets stops being evicted and created again and stays under the budget, a temporary 1.5 GiB shortage is followed down and recovered from, a start during a shortage no longer keeps the low marks; the incident''s memory line (measured driver and allocation figures, estimates named as differences, marks and state, evictions by content, the last re-created images)')
    , @('aln-shader-translate-tests', 'GPU-D7C193: hand-encoded GCN through the production decoder and translator: v_mac_legacy_f32, v_mad_legacy_f32 and v_mul_legacy_f32 multiply 0 * Inf or NaN to 0 while v_mac_f32 and v_mad_f32 stay IEEE; the negated compares (nge, ngt, nle, neq, nlt, cmpx nlg/neq, f64 neq) are unordered and true on NaN while lt, eq, lg, ge and f64 lg stay ordered; GPU-E6B831: the translator IR evaluated with NaN, +-Inf and +-0 (legacy mac/mad, compares), clamp output saturates (NaN to 0) only with DX10_CLAMP, min3/max3/med3 emit NMin/NMax with the med3 NaN fallback and no AMD extension, saturate emits NClamp, LDS exchanges get subgroup memory barriers outside 64-lane workgroups and full barriers in branches on a size-1 local id dimension')
    , @('aln-wave64-lowering-tests', 'ALN-4GDQDQ: production IR and SPIR-V on subgroup32 and subgroup64 profiles, a CPU reference for EXEC masks and lane ranks, aligned scratch bounds, partial waves, hoisted divergent ballots and cache revision, and preservation of the divergent GDS append index without workgroup barriers; ALN-Q57YTZ: SubgroupLtMask lowers to the guest 64-lane mask, a fallback ballot stays in its guest half before MaskedBitCount lowers, and a MaskedBitCount condition stays divergent', 100)
    , @('aln-wave64-ballot-tests', '64-lane masks on 32-lane subgroups: the real shaders of each prepared build whose Ballot sits inside a branch (cs 0x8c0c9537, 0xb662691b, 0x7d39f28a, 0x983cb9a0, 0x7e147ee8 and the rest of the 22; skipped, and said so, without the prepared game data) and small programs run against a machine of 64-lane waves, in several orders of the subgroups: a mask no lane can read is left out, whatever value it had before; a complete one equals the console''s in every lane and all lanes reach its barriers; an incomplete one is named with its reason; the translation, its shared memory and its revision are printed per shader; no instruction the lowering replaced is still read, at every subgroup width; 32 changed copies are noticed in 33 counter-proofs')
    , @('aln-spawn-loop-bound-tests', 'issue #10: every particle spawn loop (one GDS append per index, all writes under the append budget, counters that only grow) stops appending once its budget is spent: normal emitters keep every particle, slot and counter value; saturated, infinite, NaN, negative and extreme emitters finish within budget + 2 appends per lane with the original counter value; near-miss loops are untouched; a bounded loop is printed to the normal log; SPIR-V cached before the bound is never preloaded or warmed up; ALN-GNXP8B: the GDS compute shader cache revision named once; ALN-9GRNM5: a loop with several unconditional appends to one GDS counter under one budget (cs 0x8cdf3073 appends twice per particle) is bounded exactly like one append, counter, writes and slots unchanged, other counters or budgets and loops a constant already caps are left alone; the real cs 0x8cdf3073 decoded from each prepared build''s stream.dat (1.06 and the Asian 1.00; absent from the European 1.00) runs lane by lane before and after the bound over emitters from none to saturated and a counter at the capacity, with partial waves, two waves, interleaved lanes and a counter passing 2^32, comparing counter, writes, slots and particle contents; skipped, and said so, without the prepared game data; FLICKER-C8F261: the real cs 0x7e147ee8 and cs 0x1016fb25 (the two Wave64 ballot warnings of an NVIDIA run) run lane by lane under the native 64-lane ballot and a 32-lane subgroup-local one with every store and counter identical, and with the spawn-loop bound applied; ALN-Q57YTZ: the report''s five spawners stay bounded in each build that carries them, and the four warned shaders'' production subgroup-32 translation matches the native 64-lane run over emitters and image samples; ALN-P4LV6G: the five Ark Ship post-process compute shaders decoded from the prepared build write storage images, keep read-only buffers, and carry no GDS append, GDS shared memory, buffer store or shared loop, so the r3 and Wave64 cache revisions do not cover them')
    , @('aln-issue26-shader-tests', 'issue #26: spawn loops whose append is conditional or whose random state leaves the loop end once the pool is spent and the lane alone wants more than the whole pool, with every record, slot and budget test of the original and trips up to 2^32; pads and counts read back in order when a 64-thread wave is two 32-lane subgroups; the lost submission''s 40 compute shaders classified in each prepared build, and the report''s two spawners cs 0x2d04be9f and 0x4855a58e run lane by lane over records nobody wrote and over the ones their writer produces; a loop also ends when no draw can meet its condition (zero, one, infinity, NaN) or its random state repeats without an append, while a lane that waits 460 draws keeps every iteration; the SPIR-V orders both appends of a group and no barrier is placed after a return or in a loop; a CP DMA fill or copy in guest memory waits only for pending uploads of its range; 30 counter-proofs (copies of the source with one mistake) are noticed, each by a check the source itself passes and with the symptom of its mistake')
    , @('aln-issue26-trace-tests', 'issue #26: the GPU crash trace keeps up to 128 dispatches of an unfinished submission in order (tick 5377833 with its 40 shaders, 129 with one omitted, 1000 around the ring), marks indirect ones with their argument address, those after a barrier and the SPIR-V revision, keeps the earliest unfinished submission and separate timelines, under a tenth of the report; 8 counter-proofs are noticed')
    , @('aln-bugreports01-shader-tests', 'BugReports01 (ALN-G88X4L, ALN-MQ2MMS, ALN-UT46H3, ALN-Q9NHM3, ALN-Z4QR4W, ALN-92UYZJ): particle spawn loops with several pools (cs 0x00ef4d71, 0x5c7533ee), decided by their index (0x75b5dfe2, 0x878fd566, 0x262174e9), nested or with a standing index (0x71a55369), along the path of a particle (0x8c0c9537) and placed only where the depth buffer shows a surface (0xde5cc361) end on records with huge, infinite, negative or old values and keep every record, slot, counter, iteration and random state of ordinary ones, with free, nearly spent and spent pools, in several lane orders and as two 32-lane subgroups; a record torn by the address range loss of issue #13 is endless without the passes and ends with them; the compute shaders the six logs name in each prepared build; 28 counter-proofs are noticed')
    , @('aln-particle-loop-hardening-tests', 'particle spawn loops of cs 0x898d5278, 0xc6ca9ba2 and 0x5a5761c1, and of 0x6bd822e2 with the same fault, on the code of each prepared build: a broken reach or count, up to 4294967295 iterations, ends with the pool and leaves every counter where the unchanged shader does; ordinary records keep their particles, slots and iterations over free, nearly full and spent pools, whole workgroups, partial waves and every subgroup width; a value read after the loop keeps it whole unless no iteration changes it; no barrier, mask or shared memory is added and SPIR-V of the earlier revisions is refused; 21 counter-proofs are noticed')
    , @('aln-bugreports01-trace-tests', 'BugReports01: the GPU crash trace names the shaders of every unfinished submission of the six logs, also those between the first and the last one, counts what it leaves out, and a device lost during a wait names the submission the GPU had reached, not the one known when the wait began; a simulated loss still counts waits; 3 counter-proofs are noticed')
    , @('aln-issue25-particle-lifetime-tests', 'issue #25: blood, a COMBUSTOR''s death, gore and artillery smoke over a model of the game''s effect manager and of the renderer''s threads draw in every frame what the console draws, at 30 and 60 Hz, started again 1 to 24 frames later, with pools below, at and past their limit and over two hours; the game''s own particle shaders of each prepared build keep, move, fade and drop their particles as the original code does; 4 counter-proofs are noticed')
    , @('aln-issue11-pickup-residue-tests', 'issue #11: the glows, lights and trails of loot and ammo end with the pickup, also when the next one takes its slot, several go at once, a mission ends or a checkpoint returns, and leave no buffers behind over two hours; the game''s own pickup shaders of each prepared build draw nothing for a pickup that is gone; 4 counter-proofs are noticed')
    , @('aln-issue23-transient-lighting-tests', 'issue #23: muzzle flashes, side flashes, shells and impact sparks of single shots, bursts and automatic fire end as on the console, a shot 1 to 30 frames later brings nothing of the last one back, and two hours of shooting leave no buffers behind; the game''s own flash, flare, shell and bullet trail shaders of each prepared build; 2 counter-proofs are noticed')
    , @('aln-particle-effects-common-tests', 'issues #25, #11 and #23: every order of seven GPU writes, CPU writes, submissions and finished copies leaves the guest the newest dispatch arguments; a packet copies guest memory exactly when no queued packet still writes it, over every order of four packets and 32 interleavings; nothing finished is kept; the renderer calls both in the right order; 8 counter-proofs are noticed')
    , @('aln-bugreports02-effects-tests', 'BugReports02 (ALN-93LGF5, ALN-F7ALZY, ALN-SWWCCQ): in fights where alarmed enemies, blood, artillery, shots and collected items share pages, at every timing of the threads, each effect is drawn exactly as long as on the console, nothing of a collected item or of an earlier alarm comes back, a restart brings nothing over, argument copies 1 to 12 frames late leave no effect behind, and two hours cost the same work every ten seconds; the game''s own alarm shaders of each prepared build; a particle dispatch over the metadata of a released surface runs; the effect values of the minute line; 11 counter-proofs are noticed')
    , @('aln-issue13-memory-coherence-tests', 'issue #13: guest writes of 1 to 32 bytes, page edges, whole and partial overwrites, read-change-write, the same bytes written again, overlapping copies, reused, unmapped and migrating memory, lost device, dispatch arguments, counters and CP DMA beside plain data: the renderer''s own functions leave every byte right for CPU and GPU, compared with a plain array, on sparse and fully resident arenas, with copies made ahead and without, plus 240 random sequences; the address ranges behind it against one bit for each byte, whatever order they come in, and the page bits at the ends of their words; 20 counter-proofs are noticed, one of them the page discard a player proposed')
    , @('aln-issue13-readback-tests', 'issue #13: copies of GPU data made ahead of guest writes land in order, only when the GPU is done and only where nothing newer was written; arenas replaced, memory unmapped or a device lost in the middle; limits of windows, copies, ranges and kept guest writes; two guest threads against the renderer''s on the same pages; counters, the log lines and the call order in the renderer; 11 counter-proofs are noticed')
    , @('aln-issue13-performance-tests', 'issue #13: 4000 and 5000 guest writes in ten simulated seconds to sequential, random, reused, far apart, shared and mixed pages: downloads, waits, submissions and bytes before and after, counted and not timed; two simulated hours with a constant and a growing number of effects cost the same per minute at the end; 10 counter-proofs are noticed')
    , @('aln-issue5-frame-pacing-tests', 'issue #5: a frame from the game to the screen in simulated time at 8 to 40 ms of work, every Frame rate mode, displays from 59.94 to 165 Hz, jitter, late wakes, stalls, pauses, changed settings, an outside 30 FPS limit and two hours: a late frame flips as soon as it is ready, a slow presenter never holds the game back, a slow game is not held to the next vblank, nobody runs faster than the original game; submissions and flips on real threads; the pacing log lines; 17 counter-proofs are noticed', 1600)
    , @('aln-bugreports03-performance-tests', 'BugReports03 (ALN-NSELDD, ALN-C7FG6B, ALN-39TDJL, ALN-5SDHA5): the reported computers in simulated time by the rules of 0.3.0, of the fixes since and of now, also over two hours: a display, frame limit or layer slower than the game shows fewer frames and never slows the game, the newest frame is shown, a frame that is not shown comes back at once (also between real threads), a frame of five seconds is not made up; every Frame rate mode at 50 to 120 Hz with limits of 30, 40 and 45; the performance section of a bug report has the worst frame''s incident whole and a line with the cause for every other; 14 counter-proofs are noticed', 1300)
    , @('aln-gpu-crash-trace-tests', 'GPU crash trace and geometry output; ALN-2RDFRU: pipelines of unfinished ticks, heap kinds and budget crossings, buffer fallbacks; ALN-XXJJ7R: a GPU assertion ends through the fatal stop after the GPU trace; ALN-GLZYXD: draw, present, flip and sparse-bind ticks kept per timeline, unfinished-tick pipelines only from draw submissions, a failure on the present timeline printed as one, one fault report and the first failure''s trace kept; issue #10: an unfinished submission names every compute shader, at most 16 graphics pipelines and its newest 128 dispatches in order; ALN-S396F4: trace lines stay whole while another thread writes to the same unbuffered log, an indirect dispatch is printed as indirect (not 0x0x0), line writer cut and format, Vulkan layers and drivers chosen through the environment listed with paths hidden, a module in the game folder marked as such; ALN-X3L4LH: a texture binding is redirected to the depth-stencil image linked at its address only when that image holds the binding''s levels and layers (the report''s 16-layer storage view on a 1 x 1 depth image; levels and layers checked each on its own, zero-sized and overflowing ranges, stale, unregistered and missing links, run on headless Image objects), every depth redirect site passes its view range, a resolved image must cover the requested levels and the requested layers each on its own, Image::GetBarriers partial, full, repeated and zero-sized transitions index only existing subresources, and the report''s transition logs the image metadata once before the barrier assertion ends the process; ALN-PJ28VW: the report''s Intel Arc event shape (a submit and wait per draw tick, DrawRec and present submits between them, tick 1019599 never completed, the wait on 1019601 ended by the semread loss) prints how long each timeline had not advanced, how long the failed wait ran, the longest wait that returned and a wait still pending, the newest 48 events in full with their age, older successful submits and waits as one line per thread and timeline while other events stay whole, under 9 KiB; compute subgroup width on the device line (64 required, fixed, chosen by the driver, unknown); ALN-JBAVZY: a device fault address placed among the buffer device address ranges recorded at creation and destruction (inside with offset and guest address, at the first byte, at the end and past it, outside with the nearest ranges, a destroyed buffer, a reused address with the destroyed one named, two overlapping buffers, nothing recorded, instruction pointers not compared), a fault report reading while another thread creates and destroys buffers, the map bounded at its capacity, the cost of the notes and records measured; the unfinished tick names its raw device-address readers apart, and the trace states a warm or cold shader store with the shaders translated and restored from disk; ALN-SWYMQ3: every vkCmdCopyImage region of Runtime::CopyImage stays inside both images (the report''s 4 layers into a grown 5-layer image copies layers 0..3 and leaves the fifth to the guest upload, 5 into 4, matching layers, partial mips, mismatched sizes, 1 x 1 tails, 3D into a deeper or shallower 3D, 2D array into 3D and back with too few or matching layers, aspects per side), and the report''s event order (the coerced copy between the wait on draw tick 1100000 and the DrawRec submit of 1100001, the semwait loss on 1100003) prints the copy kind, both images'' type, color or depth, layers, base, levels, size and format, the destination''s prior layout and the layers copied, once per coerced mip, never for matching layers; ALN-LFSFCL: a recovered sparse backing allocation is named in the trace with its pieces, memory type and GPU wait; ALN-P4LV6G: the earliest of eighty unfinished draw ticks is kept past the ring with its shaders, first and last bound buffer and image descriptors, and its submission wait, while the old four-set ring loses it')
    , @('aln-gpu-fault-artifact-tests', 'ALN-P4LV6G: the local VK_EXT_device_fault vendor binary artifact: the session log stem names <stem>.gpufault.bin, a taken name moves to _2, the 1 MiB limit truncates and reports the written size, empty or missing data writes nothing, a failed or blocked path returns without a partial file, and the twenty-numbered-attempt bound stops; isolated temporary folders only')
    , @('aln-gpu-recording-tests', 'GPU-E6B831: an attachment written by one rendering instance and used by a later one gets one attachment-stage barrier, continuing instances none; GPU deferred command recording; ALN-ZD2B4D: BoundState deduplication and invalidation, DynamicState::CommitWith fast path, and 1500/2500/5000 draw-per-frame recording benchmark')
    , @('aln-device-lost-tests', 'graceful device lost: the first VK_ERROR_DEVICE_LOST (queue submit, sparse bind, semaphore wait or read, fence wait, acquire, present, swapchain creation) owns the root cause, thread and tick, later reports and other errors never replace it and print at most four consequence lines; threads meeting the loss at once elect one owner; no submission, sparse bind, acquire, present or wait reaches a lost device, waits leave at once, also a wait already in progress on another thread, nothing counts as completed and retirement waits for real ticks; VK_EXT_device_fault asked once, a failed or missing query still ends the run; one shutdown through the fatal stop with the root cause, device and fault as the crash reason, from the detecting thread; a later GPU assertion is a consequence; ALN_SIMULATE_DEVICE_LOST drives the same handler; every Vulkan call site goes through it; closing the window after the loss leaves the exit to the crash report; the startup checkpoints of the frame pipeline print once, the first Vulkan submission only after it reached the queue; ALN-S396F4: device-lost lines, the GPU trace, GPU log lines and the periodic frame rate, stepper and audio lines are written with one write each; ALN-BCTMSR: the scheduler and presenter with every tick wait attributed and the swapchain clear only when needed still route every Vulkan call through the device-lost path, and the GPU waits line is written with one write; ALN-VECBNJ: the GPU idle and pipeline build counters add no Vulkan call outside that path; ALN-PJ28VW: the report''s path, a loss first met by a semaphore read on the GPU command thread, keeps one owner, one trace and one shutdown; ALN-JBAVZY: the report''s loss first met by vkQueueSubmit with an invalid read at 0x100003000 placed once in a recorded sparse arena with its guest address, an instruction pointer not compared, the raw device-address readers of the unfinished ticks named as candidates, later consequences parked without a second report; an address outside every buffer and no raw reader both said as such; the largest fault section under 6 KiB; ALN-SWYMQ3: the report''s loss first met by vkWaitSemaphores on draw tick 1100003 with the instruction pointer fault (0x2000509e0) listed before the invalid read (0x77b940000): the read alone placed among the buffer ranges (outside every buffer with the nearest below, or inside a live buffer reusing a destroyed one''s range, both named), the instruction pointer never compared, no raw reader said as such, the vendor binary size kept, later submit and counter-read losses parked without a second report')
    , @('aln-renderer-selection-tests', 'renderer selection; ALN-GNXP8B: the Options menu header with the capture row')
    , @('aln-opengl-backend-tests', 'OpenGL backend (no context)')
    , @('aln-opengl-perf-tests', 'OpenGL write watch and stream (no context)')
    , @('aln-cursor-tests', 'cursor visibility: last device (mouse move, click, wheel, keyboard, controller), key repeat and host shortcuts ignored, overlay and focus restore the previous state without flicker, stick and trigger thresholds match the game''s (drift the game ignores never hides it), held input on several controllers never overrides the mouse, reconnect starts fresh, one Show/Hide per real change, cursor shown when the window goes; mouse aiming: the stick for a cursor position (letterbox, stretch, origin, vertical scale, dead radius) and through a mission camera (every direction, camera turns and tilts, the character away from the middle of the screen, no ground under the cursor), and with mouse_enabled the cursor is never hidden')
    , @('aln-effect-counts-tests', 'the four hooks in the game''s code that creates a buffer, on every prepared build: each effect counter gets a page of its own, new buffers are filled and cleared without a wait, exactly their bytes; other code, code that is there twice or too little room installs nothing, all other bytes stay, the port''s other hooks (mouse aiming too) install before and after; the game''s own allocator and creation function run beside a model, a nearly full heap is used as the game does it, larger alignments and sizes that would run over, several threads, the effect_counts setting, only with Vulkan, the log line; changed copies have to be noticed')
    , @('aln-pr30-particle-memory-tests', 'new buffers and counters through the renderer''s own cache: no GPU data, guest write or late copy is lost or lands on a new buffer, reused addresses, refused writes, GPU copies, several guest threads; 13 loads and simulated hours for version 0.3.0, before PR #30, the PR as proposed and the integrated version: waits, downloads, bytes, staging and heap use; changed copies have to be noticed')
    , @('aln-mouse-aim-tests', 'mouse aiming (PR #29, issue #24): the aim against an independent camera over window shapes and display scales, which device aims, clicks and wheel, whose position counts, the F1 rows and saved settings, the camera hooks beside the particle memory hooks; 20 counter-proofs are noticed')
    , @('aln-mouse-input-tests', 'issue #24, PR #29: the mouse, the keyboard and up to four virtual controllers through the real window, F1 menu and pad code: every input bound to every action, devices taking turns and all at once, focus, minimise, resize, display and scale changes, touch and trackpad, clicks kept by F1 and the text dialog, the F1 page drawn at ten sizes and three scales, two threads, and the game''s own controls tables of each build naming what every button does (R2 shoots, R1 is melee); the cost of a frame with the mouse off and on')
    , @('aln-mouse-session-tests', 'issue #24, PR #29: whose place the mouse aims from in each build''s own player handler: host, clients in every seat, two to four local players, late join, lost host, reconnection, another room or seat, death, revival, respawn, another character, invasions, late data, and the game''s menus, which end the aim; the game''s thread beside the pad''s; the cost of the traps and hooks')
    , @('aln-mouse-launcher-tests', 'issue #24, PR #29: the launcher''s own Controls page with the Mouse section, drawn without a window: off by default, every button bound, the reset, older and damaged settings, what the game and F1 read back, by mouse, Tab, arrow keys and controller, locked while the game starts, and its layout at every window size of six displays at 100, 150 and 225 percent')
    , @('aln-cheat-integrity-tests', 'character integrity: a character is marked as modified only by a cheat that changed the game: mouse aiming, installed traps and cheats switched on without an effect mark nothing, real cheats still do, per character, over restarts, imports, damaged and unreadable saves, in each build')
    , @('aln-cheat-integrity-proof-tests', 'character integrity: the same on changed copies of the trap handler and the integrity record; each change has to be noticed')
    , @('aln-integrity-released-tests', 'character integrity: version 0.3.0 on its own sources from the history of this repository: which characters it marked as modified without a cheat, by mission, menu, seat, Online play and restart, through each cheat hook of the three builds, and that its integrity record and its login are the same for such a character and for one with any of the 11 cheats')
    , @('aln-integrity-recovery-tests', 'character integrity: characters marked by version 0.3.0 stay marked, an unknown one is never verified by playing, and every mark made since keeps the cheat, the version and what the character was before: over restarts, failed writes, damaged records, another computer and four threads')
    , @('aln-integrity-amnesty-tests', 'character integrity: the one recovery of characters version 0.3.0 marked, on the player''s computer: the old mark goes only when the Worker says so and only for its character, each of the 11 cheats marks a recovered character for good and keeps its cause, old copies of the record and another run of 0.3.0 lift nothing: one to four local players, every hook of the three builds with every cheat off, mouse aiming, failed writes, damaged, lost and later records with each of the 11 cheats, an end between two writes, every state the two files can come back in, when a mission began: paused from 1 second to 10 days, over levels, resends and slow answers, at the two places the scripts of each build begin and end one, a cheat while the Worker answers, four threads')
    , @('aln-aim-camera-tests', 'mouse aiming''s camera hooks: only game_camera''s matrix is taken, a new camera in its memory ends it, the player''s place counts for a quarter second; the sites on each build, any changed byte refuses and writes nothing, both installed hooks run and leave the replaced instructions'' work done, side by side with True Ultrawide''s')
    , @('aln-window-tests', 'window fit: fit only when needed, no 80 percent cap, border fallback, centring per monitor, launcher offers every size and the saved size is never rewritten; window titles: game and launcher window and branding are Alienation, the SFO TITLE never controls the caption')
    , @('aln-launcher-renderer-tests', 'launcher renderer and frame cap: Windows tries Direct3D 11 (d3d11.dll and dxgi.dll pinned from System32 first, a failed pin skips it, no explicit unload) then the software renderer on GDI, Linux SDL''s first working renderer then software, --launcher-renderer or ALN_LAUNCHER_RENDERER=software forces software only, direct3d11 keeps software after it, unknown values are ignored and the option wins over the variable; an attempt counts only after a hidden window, the renderer, a texture upload, clear, draw and present and the Dear ImGui context and both backends, each stage failing in turn with a fake system: the attempt released before the next starts, no object left alive, none freed twice, every attempt failing leaves nothing open and lists each renderer with its stage; 20 headless open/close cycles each of Direct3D 11 (pin before the window, validated first frame, launcher textures drawn and dropped, release in order, reopened), of Direct3D 11 failing at a different stage then software, and of software recovery with Direct3D 11 broken, plus a total failure followed by a clean start: no object left alive, none freed twice, none used after release, no texture of an earlier renderer used, pinned modules never released (simulated objects: no window, no Direct3D, no driver); host steps on the real SDL and ImGui calls, release order textures, probe texture, ImGui renderer and platform backends, context, renderer, window, then SDL, a second Close does nothing; a launcher that cannot draw shows a system message box and starts no game; the launcher closes before the game starts in this process, the explain dialog uses the same host, never the game renderer; 60 Hz deadline cap independent of the display refresh (60, 59.94, 120, 144, 165 and 240 Hz VSync or none), no drift, no burst after a stall, first frame and restore drawn at once, events pumped before every frame, no spin, minimized and hidden behavior; telemetry (renderer selected with request and its source, pacing mode, loop sample, UI thread CPU share reset after a minimize and clamped, present stall, excessive rate) as tokens only, with no path or free text')
    , @('aln-launcher-startup-tests', 'Q8M4Z launcher responsiveness: the pages-ready line names each startup step''s milliseconds, L8R5X: the interaction trace names focus, first motion, down, up, key and pad (arrival and handling), the first release with its item, disabled and popup state, the first page change and the longest UI block with its segment, once at the page change and at 10 s or on closing; the graphics card detection runs on its own thread (a click during it is applied, which a UI-thread probe cannot do), is taken without waiting, refuses a second start, and is joined before the game starts; launcher startup without Vulkan: the probe on scripted systems (loader or entry point missing, Vulkan 1.0 to 1.2, version query, no driver, instance and enumeration failures, no device, unusable devices, several cards named once) never reaches the asserting renderer instance and puts the dispatcher back; the graphics card list with its gpu_probe.pending marker (written during the probe, removed after it, a leftover one skips the probe until Detect again), software recovery never probing, out-of-range answers bounded; the probe only after three shown frames and half a second; an empty list keeps the saved card; --launcher-renderer never saved, never given to the game process, kept by an update restart; Play still checks Vulkan')
    , @('aln-present-tests', 'presentation: swapchain image count, present mode, Gamescope detection and flip pacing; swapchain health: acquire and present results classified (success, suboptimal, out of date or lost surface, failure), a suboptimal acquire is a usable image consumed like a success (ALN-XXJJ7R), 120 persistently suboptimal frames give one recreation with none skipped, recovery and a later suboptimal allowed once more after 240 presents, suppression ends only after a clean acquire and present, a surface alternating clean and suboptimal frames recreates at most once per 240 presents, a device loss while creating the swapchain goes to the device-lost owner, out of date and window, VSync and HDR recreations are never held back, the loading frame honors a pending recreation, no device wait on the frame path; ALN-BCTMSR: the swapchain clear is skipped exactly when the blit writes every pixel (4K, 1440p, native ultrawide, Stretch) and kept for letterbox and pillarbox (16:9 on ultrawide, 4:3, the report''s 3571x2009 window), through Borderless and Windowed switches, over every surface and image ratio swept; ALN-VECBNJ: presentation unchanged by the stall diagnostics; ALN-ISSUE5: flip pacing with the 30 FPS flip filter; one Gamescope detection also decides the sessions whose controller input is never held back for focus')
    , @('aln-frame-pacing-tests', 'GPU tick waits ending and starting on other threads at once always keep the start stamp (8 threads, the unlocked version fails it); Frame rate: presentation pacing, game speed and network work equal at every rate; repeats planned per vblank interval: exact presents a second for every setting on 60 to 240 Hz displays, 90 as 1 and 2 presents per interval with 8.33 ms gaps, gaps never shorter than the interval allows, no drift over an hour, missed repeats dropped after a late wake or stall, live rate changes; the vblank clock repays at most two periods after a stall and still averages 60 Hz on a 15.6 ms timer; the refresh follows display mode changes; ALN-U3T5UQ: under Gamescope presents never outpace the display (60, 90, 120 Hz), no repeat backlog; Issue #5: a 34 FPS game shows 30 at 30 (ALN-ISSUE5), 34 at 60, its 34 frames plus repeats at Unlimited, repeats capped at a known refresh (60 to 360 Hz) in every present mode with no guest flip dropped, 30 completes all 60 flips, frame counter and title show the game FPS before the presented rate, once-a-minute log line; Issue5Diag through the real accounting: 59.94 steps 100%, 30 slow steps 50%, 34 slow steps 56.7%, 60 FPS with Unlimited repeats 100%, no setting, display or Frame rate change alters it, fast steps drop the same lag, first line at 60 s and ten in ten minutes; ALN-BCTMSR: 39 to 47 game FPS on a 120 Hz display keep flips, steps and game speed (FPS / 59.94) at 60, 90 and 120 and while switching, repeats only fill the cadence; the GPU waits line once a minute after the Frame rate line, every tick wait attributed to its call site (not only under ALN_PERF_DIAG), ranked, zero-length waits counted, extra sites folded, concurrent waits exact, presentation frame waits, one line under the log limit; ALN-VECBNJ: the stall snapshot''s GPU probe (flip requests, draws, pipelines built, tick waits, GPU command thread idle or busy, pipeline builds running and since when, never a stale or negative age) and where each counter is fed; ALN-AWMHBY: the stepper model runs the scripts'' max frame skip 0 (one step a frame, the rest of the lag dropped, fast or slow steps alike; the engine''s default 4 only before the scripts) and the scripts'' flip rate (29.97 flips every second vblank); original 29.97 gameplay and 59.94 menus at full speed with a fixed delta per step; simulated 20, 25, 30, 40 and 60 FPS hosts: game speed is frames times step, never above real time, 29.97 never slower than 59.94 and full speed from 30; the report''s 21 to 31 FPS windows reproduced through Issue5Diag (35 to 52%) and their 29.97 outcome; menu to gameplay to menu switches keep wall-clock time with no dropped step and slow only the heavy stretch; Frame rate 30, 60, 90 and 120 on 60, 89.89 and 120 Hz show every 30 FPS flip and fill only the cadence; peers at either rate simulate the same game time; loader, Options menu and launcher wiring; ALN-FPS-UI: pacing and stepper unchanged, one Frame rate row in the launcher and the Options menu saving both keys; ALN-8EWF87: Frame rate 144 on the report''s 119.98 Hz display repeats at 120, every setting on 60 to 240 Hz displays keeps each planned repeat inside its vblank interval (never due at the next flip), a wake past the interval drops the rest; the flip stall line with the report''s counts (flips, pending, requests, last request and flip taken, presenter queue and busy time, frames replaced, display buffer label, free frame and GPU tick waits, frame rate, cadence, display), counts behind busy locks shown as unread, never a negative age; wait stamps cleared on exit, overlapping tick waits keep the first start; wiring in the driver, GPU command thread, presenter, scheduler, equeue wrapper and boot diagnostic; ALN-EXMWMN: the GPU memory fault mark brackets each read and write fault once, nests, does nothing until the VideoOut driver installs the runtime hooks or with only one hook, and every fault runs the signal handler on the faulting thread; ALN-ISSUE14: presentation rate independent of game speed; ALN-ISSUE5: Frame rate 30 shows a flip once two vblanks passed since the last one shown, so a game at 30 or below (by frame time or flip rate) is never halved (the old index rule showed 16, 20, 30, 34 and 40 FPS games at half) while a 60 FPS game still shows 30; Original 29.97 and Enhanced 59.94 on normal and slow hosts at 30, 60, 90, 120 and Unlimited on 60, 75, 90, 119.95, 120 and 144 Hz displays keep flips, steps, flip waits and game speed, repeats fill exactly the cadence and never pass the refresh; steps, new frames and presents kept apart (30 Original at Unlimited: 30 / 30 / 120); closing the window logs the minute in progress (10 s at least), answered once, bounded wait, nothing after a timeout, never after a device loss')
    , @('aln-audio-backlog-tests', 'audio: a queue more than 100 ms above the target is stale (at the threshold normal, one byte above stale; 256 and 512 frame stereo float, 2048 frame 8-channel float, mono), invalid sizes and negative queues ignored, no wraparound, a drop resets the steering window and cadence correction and reports the dropped milliseconds, a normal queue changes nothing; runtime_audio.c contracts: check after SDL_GetAudioStreamQueued and before starvation and steering, one SDL_ClearAudioStream only for a stale queue, silence prefill, steering and starvation statistics kept')
    , @('aln-command-snapshot-tests', 'command memory read in place, as the GPU does: late patches by the game and packets that rewrite words ahead of the command processor (top-level, nested, chained, compute DMA dispatch dimensions 0x0x0 and 8x2x8) are read; first written unread word at stream start, middle and end, sub-dword and out-of-range writes, attributed to the overlapped stream only; indirect buffer ranges validated (address 0, overflow, unmapped, partly mapped, largest IB, zero size); liverpool.cpp contracts: no submit-time copy, five validated IB sites, graphics self-writes drained before parsing continues; guest-visible completion follows the recording it reports: EOP after its draws and their host copies, WriteData and EOS after host copies and deferred signals, GPU idle only after the draw pipe drained and deferred signals ran, WAIT_REG_MEM drains before waiting on memory, and zero preparation workers disable submission copies entirely')
)
Add-Suite $s 'python' 'tests\display_aspect_tests.py' 'display size, aspect and ultrawide sites against the real executables'
Add-Exes $s @(, @('aln-true-ultrawide-tests', 'True Ultrawide: 16:9, 16:10, 4:3 and 5:4 unchanged; video side fill: only title.mp4 and intro.mp4 (any case or separator), from their first frame until stop or close, and only above 16:9; splash, Sony and XDEV logos, loading, cutscenes and every other source never get it, the policy resolved when the source is added, the centred video keeps its retail pixel size, the bands equal the rest of the frame, the fill is the video''s own edge pixel at the video''s edge and fades smoothly to a dim ambient, replaces only black pixels, one value on the existing post-process pass and no second decoder; menu UI stays retail 16:9: no menu layout, curved-screen, map or camera patch exists; the in-game pause and screen-change covers (the pause dimmer, four game covers and five menu covers, plain HUD boxes) widened on their two x operands to +-4 HUD units so they reach every launcher shape up to 32:9, identified by mesh variable, calls and constants in each build, fingerprinted and unique, nothing else in the bytecode changed, requested only above 16:9, the pause foreground boxes kept inside the 16:9 area; OpenGL and Direct3D 11 are development-only (a release selects Vulkan, no build script enables the switch), so the video fill is Vulkan only; 2560x1080, 3360x1440, 3440x1440, 3840x1600, 5120x1440 and the launcher''s 21:9 and 32:9 shapes active with finite math', 500))

$s = 'Controller and UI'
Add-Exes $s @(
    , @('aln-controller-prompts-tests', 'prompt style, patch identity and glyph table')
    , @('aln-menu-buttons-tests', 'Asian Menu Buttons: Confirm and Cancel per build')
    , @('aln-options-shortcut-tests', 'Issue #1 Options menu controller shortcut (L3 + R3 Original, View / Back + D-pad Up, L1 + D-pad Up, R1 + D-pad Up, Off) in controller_options_menu: a missing key or an older file keeps L3 + R3, every choice saved by the launcher reads back the same in the launcher and the video core with the other lines kept, unknown values fall back to L3 + R3, Reset and the run log; recognition per controller from button events: once per press in either order, a held chord never repeats, a partial release never re-arms, buttons of two controllers never combine, a disconnect or lost focus forgets what was held, Off never fires (an empty chord used to fire on every other event), L3 + R3 left to the game under another choice; the pad layer hides the chord from the game only once complete and each button until released, never single buttons; the Controls page text; F1, F10 and the cheats untouched; the completing press reaches neither the menu nor the game; P8K3F: routing of the chord buttons while the menu is open (a chord button held back until the chord drops it or its release lets it through as a whole press, another button''s press first, no chord across controllers, dropped on open, forget and lost focus) and the real Options menu on headless ImGui with L3 + R3: opening and closing by the chord in either order, held 40 frames or in one frame, never moves the page or the row, a partial release sends nothing, D-pad, L1 and R1 alone still navigate, two controllers never close it, an unplugged controller or lost focus leaves no gamepad key down, settings unchanged; ALN-GNXP8B: F1 Graphics has no Visual Diagnostics or Capture now row; F1 opens the Options menu as before; the Visual Diagnostics Shortcut visual_diagnostics_key on the Controls page (F3 default, F3 to F9, F12, Insert, Home, End, Page Up, Page Down, Off; keys used by controls, port hotkeys or an active developer pad recording left out); ALN-3C8F21: with ALN_PAD_RECORD set a saved F9 never toggles Visual Diagnostics (the runtime_pad.c condition, saved key unchanged), F9 toggles in normal play, the help text naming the key or saying it is disabled, one toggle per press without repeats and without the menu, Ctrl, Alt and the system key left to the system, the controller shortcut unchanged; ALN-E6B429: the help says F3 starts and stops recording, captures are automatic and the log is sent only through Bug Report')
    , @('aln-gameplay-frame-rate-tests', 'ALN-FPS-UI: one Frame rate setting (30 FPS (Original) = gameplay 30 with frame_rate 60, 60 FPS, 90 to 240 and Unlimited as 60 FPS gameplay with repeats): through the production flip filter and repeat cadence and the driver''s flip_rate rule, 30 Original shows 30 in gameplay and 60 in menus with no repeats, 60 Enhanced 60, 120 repeats at 120 (none on a 60 Hz display), slow games never halved at 30 Original or an older Custom 30 (ALN-ISSUE5); a fresh installation and Reset give 30 Original in the launcher, the game start and the video core''s reader; each choice saves both keys and reads back the same in all three; older files (only gameplay_frame_rate, only frame_rate, 30 gameplay at 30, 120 or Unlimited, 60 Enhanced at 30, invalid keys, CRLF) read the same in the launcher and the game, a pair no choice stores shows as Custom and is kept, 30 Original never becomes Enhanced on its own; the in-game Options menu has one Frame rate row with the launcher''s choices, presentation live, both keys saved in one write, the gameplay rate pending until a restart, a Custom pair steps to 30 Original; ALN-AWMHBY: Original unless exactly 60; ALN-ISSUE14, ALN-ISSUE5: 30 Original stays the default; settings files only in a guarded folder inside the build tree', 150)
    , @('aln-launcher-ui-tests', 'L8R5X first interaction: on the real sidebar the first click right after the first frame selects its page at 100, 125, 150 and 225 percent and maximized, hover alone selects nothing, clicks queued behind a stall replay in order, focus lost and regained does not eat the next click, graphics card detection running in the background never holds a page change back; ALN-NOCLIP: the launcher''s real Cheats page draws seven rows with No Clip last, its Off and On kept for this launcher session and never in the settings, disabled without its verified hooks, its help naming LB + RB and Home for the ground reset and keeping the session note; launcher window: saved placement restored on any display (negative coordinates, partly visible), rejected when its display is gone or the area shrank with maximized and fullscreen kept, healed once settled, never saved while minimized, maximized or fullscreen; settings round trip, old and damaged values, failed save keeps the file; default and minimum size at 100, 150 and 225 percent; placement and display log lines; Escape and the gamepad cancel leave the Bug Report description without losing typed text (real ImGui, no window), a held Escape is one press, a pop-up closes without quitting, Quit, Alt+F4 and the close button; startup stages once each, window shown only after its first frame is presented, the graphics card probe after the loop''s frames; sidebar scrolling on TRG''s real launcher frame (patch 0019) at 100, 150 and 225 percent: no scrollbar and no scroll when every page fits, scroll range and clamps, the current page revealed when it changes or the window is resized and the scroll kept otherwise, wheel over the sidebar scrolls only it and over the page only the page, clicks on scrolled rows, arrows, Tab and Shift+Tab, D-pad and A keep the focused row in view, badge on its row, drawing clipped to the sidebar, continuous resizing, labels in the system font beside the scrollbar; Lote 11: the real Bug Report page and My reports on headless ImGui frames (loading view while the logs are listed off the UI thread, Show opens the reply first and marks only that report seen, Yes/No disabled while an answer is on its way and not kept when unreachable, Still happening offers Send a new report and the current logs, closing with work in flight; RNK-C8F517: the real Rankings page drawn from canned answers at 900x560 and 1280x720 and at 100, 150 and 225 percent (tabs, Updated and Refresh on one row, three Ark Ship filters and two Invasion filters in one compact row with Show Me, no settings rows, tables inside the page, Leagues 70/30 beside the ladder and stacked when narrow, paging, empty, offline, connecting and unsupported states)')
    , @('aln-bugreports07-launcher-tests', 'BugReports07 (ALN-B2J5JN): the Leagues and My Records tabs of the launcher''s real Rankings page on headless ImGui frames: every length of XP up to 9,007,199,254,740,991 for ten players at 100, 150 and 225 percent in four windows, nothing cut and no name covered, long and Asian names, resizing, columns kept for small numbers, an older Worker''s numbers, with 7 counter-proofs')
)
foreach ($choice in 'back+dpad_up', 'l1+dpad_up', 'r1+dpad_up', 'off') {
    Add-Suite $s 'exe' 'aln-options-shortcut-tests' "P8K3F: the real Options menu on headless ImGui with ${choice}: the chord opens and closes it without moving the page or the row in either order, held or in one frame, its buttons alone still navigate, two controllers never complete it, unplug and lost focus leave no gamepad key down (Off: no pair of any choice opens it, F1 does, L1, R1 and D-pad act on their press)" @{ Args = @('--navigation', $choice); Label = " (--navigation ${choice})"; MinChecks = $(if ($choice -eq 'off') { 8 } else { 40 }) }
}
Add-Suite $s 'python' 'tests\controller_prompts_static_tests.py' 'Xbox and PlayStation prompt data, mapping and callout scenes'
Add-Suite $s 'python' 'tests\prompt_language_tests.py' 'prompt glyph atlases, font cells per language and build, and DLC language independence'
Add-Suite $s 'python' 'tests\python_bytecode_tests.py' 'isolated Python runs disable bytecode caches and prompt checks export nothing'
Add-Suite $s 'python' 'tests\tree_snapshot_tests.py' 'working tree snapshots detect changes, errors and warnings deterministically'
Add-Suite $s 'python' 'tools\prompts\verify_prompts.py' 'generated controller artwork, mip chain and callout anchors' @{ Args = @('--no-export') }

$s = 'Game patches'
Add-Exes $s @(
    , @('aln-skip-intro-tests', 'Skip Intro: hook sites, state logic, input contract, startup video')
    , @('aln-stepper-diag-tests', 'Issue #5 Issue5Diag: stepper sites of the three builds from the production fingerprints, another build''s offsets and changed code refused, unsupported build writes nothing, the hook only reads steps (+4), skips (+8), the stepper milliseconds and the step, dropped steps only from skips, bad values rejected, each report empties the window; ALN-AWMHBY: the accounting the slow-motion analysis reads (game speed = steps / (steps + skips)); ALN-ISSUE5: the same accounting behind the closing summary')
    , @('aln-bugreports06-stepper-tests', 'BugReports06 (ALN-M6M8EG): the game''s own frame update and stepper of each prepared build with the step recovery at both simulation rates: 60 FPS from 15 to 240 frames a second and 30 FPS (Original) from 10, uneven and changing rates, stalls of 16 ms to 30 s, steps of 1 to 30 ms, hordes, sessions of 1 minute to 10 hours: normal speed while the processor can, never faster, no step lost at a rate it can hold, 30 FPS (Original) stays at 30 steps a second, no step made up after a stall or by a computer whose steps are too slow')
    , @('aln-bugreports06-menu-tests', 'BugReports06 (ALN-M6M8EG): the game''s own frame rate calls at its start, in menus, on loading screens and in missions of each prepared build: 30 or 60 as the one Frame rate setting says over a thousand transitions, menu times of 100 ms to 60 s, 17 frame limits with and without frame generation as on a Steam Deck, the report''s menus at half speed before and at normal speed now, and the log line that names what holds the frames back')
    , @('aln-bugreports06-simulation-tests', 'BugReports06 (ALN-M6M8EG): several steps in one frame through each prepared build''s stepper and controller code: a modelled mission with the same buttons in the same steps is the same at every frame rate, clicks, double clicks, wheel, held buttons, purchases, grenades and four controllers count once, two computers at different rates stay together, effects are worked on once a frame, and nothing of the game but the stepper''s clock is written')
    , @('aln-bugreports06-original-tests', 'BugReports06 (ALN-M6M8EG): the game''s own code of each prepared build over one to four steps a frame: its game step, component dispatcher and physics component update with their order, count and step length, and the Phasing Mutant''s own script with its states, glow and sounds, the same however the steps are grouped')
    , @('aln-bugreports06-video-tests', 'BugReports06 (ALN-M6M8EG): the port''s video player over a video of each prepared build while the frames run one to four steps: pictures at their time, the clock as the wall clock')
    , @('aln-exit-game-tests', 'Exit Game: bytecode patch, hook sites, localized rows')
    , @('aln-exit-game-menu-tests', 'Exit Game rows in the real menus of each prepared build')
    , @('aln-store-shortcut-tests', 'PlayStation Store shortcut of UPGRADES / STATUS: only the Triangle test and the hint lookup change on 1.06, the Triangle path no longer reaches the commerce dialog and the hint is nil, 1.00 EU and 1.00 KR have none and are left untouched, any changed byte refuses the patch, Purchased Content, controller prompts, Exit Game and True Ultrawide patches unaffected')
    , @('aln-unx-assignments-tests', 'UNX-C7E591 Unlock UNX Assignments Early on each prepared build''s real Stated bytecode: only the world level constants of the Assignments tab, its getBounties request, the bountiesUpdated event (UNX-6E2B91) and (1.06) its entry change, one byte each; the gates open for every world level when patched and stay closed below level 1 when not; a changed byte, name or header word refuses the patch and writes nothing; unknown builds refuse; Store shortcut, True Ultrawide, Exit Game, Online status and every cheat site still verify on the result; INV-F9C327: the Battles map''s room search rule runs its check while UNX is online too, one jump operand per build, a changed window or check refuses and writes nothing, the invasion sites still verify; INV-T7B492: the map''s start and both tests of Network_Manager''s Scan rule are switched with it, all four or none, each original and patched operand checked and a change before, in or after any of them refusing with nothing written; INV-N8F247: the squad host''s Leave branch of Network_Manager sends its own update_room_filters through the join path''s send helper (host only), sites pinned per build, the exact appended code, one jump operand changed, no second patch, a changed Leave, join, helper or loop byte or a short buffer refusing with nothing written, the invasion sites still verify')
    , @('aln-build-parity-tests', 'COMPLETE-GAME-BUILD-PARITY-A7E9C4: the scripts of CUSA00062 1.00 and CUSA04430 beside those of the 1.06 update on each prepared build''s real Stated bytecode: every value a later update corrected (pickup ranges of cores and keys, weapon pull, mortar and Sniper aim, Leaper, flamethrower, Blob, poison cone, teleport wait, the no-shots trophy, hit perks not for a squad mate) read through the game''s own code, before and after the port''s patch and every other script patch of a game start; the inventory of settings, difficulties and port sites of each build; refused on any other code, build or size, each of the five groups whole or not at all; a check per changed copy of the patch')
    , @('aln-build-parity-behaviour-tests', 'COMPLETE-BUILD-PARITY-SECOND-PASS-D9E4B7: the same piece of the scripts of CUSA00062 1.00, CUSA04430 and 1.06 run on each prepared build''s real Stated bytecode, as released, with the port''s patches and beside 1.06: menus after the stick is let go, a slowed Brute, what a Wraith follows, effects of no player, the text box, a shield''s size, a hive without aliens, melee kills, cores taken out, the explosion of an old beacon, kills in the bestiary, the XP of a division for missions and HUD, the next league after a round; the league names of 1.00 in all 18 languages through the installer; squads made on the BATTLES screen of 1.00; toxic pools far from the players; a check per changed copy', 155)
    , @('aln-bugreports02-phasing-tests', 'BugReports02 (ALN-DWGVBQ, ALN-YYXTWD): the Phasing Mutant''s own code of each prepared build, before and after every script patch of a game start: it glows and then vanishes in one step, comes back at full glow, shows itself after a hit and only near a target that sees it, and enemies without the ability never vanish; FSR 1 does not run at the output''s own size; 5 counter-proofs are noticed')
    , @('aln-text-fix-tests', 'ASIA/KR Portuguese Voice-Over Language text fix', 45)
    , @('aln-text-languages-tests', 'POST-030: new texts language by language on made-up games of 18: one that cannot be changed stays as released and stops no other; a check per changed copy', 22)
    , @('aln-six-difficulties-tests', 'COMPLETE-BUILD-PARITY-FOURTH-PASS-F7C3A9: the six difficulty levels of 1.06 in CUSA00062 1.00 and CUSA04430 through each prepared build''s own scripts: levels, unlocks, rows, icons, focus, names, wins and saves, the two levels of the Ark Ship, and the difficulty screen''s layout with both prompt styles at four widths; a check per changed copy', 53)
    , @('aln-level-cap-tests', 'COMPLETE-BUILD-PARITY-FIFTH-PASS-B9D7E3: hero levels above the 30th up to 299 in each prepared build''s own scripts beside 1.06: the limit, the XP of a level, the XP an updated hero keeps, rises, screens and the level the Worker gets; a check per changed copy', 26)
    , @('aln-balance-parity-tests', 'RELEASE-040-PARITY: the balance tables of CUSA00062 1.00 and CUSA04430 as the port serves them beside those of the 1.06 update, read from each prepared build: health, damage, XP and timing of every alien and hazard at levels 0 to 100, nothing else changed, all tables or none, a table that is not the known one refused; a room with a reward in every battleship; the game''s own choice of a rarity run from each boot image: with the port''s hook the older builds pick as 1.06 at each of the six difficulties, and other code is refused; the game''s own health code in each build: the 28 places that make a health start it whole, healing stops at the highest health, a new highest health keeps the share at seven shares and three times over, 1.06 alone lets a returning local player start at half; the Arch Vile''s beam over a whole attack; the room of each table to the byte, a failed packing or unpacking, the soldiers put in place of others in 1.00, a revival with its share and a hit taken once; a check per changed copy')
    , @('aln-departed-player-tests', 'COMPLETE-BUILD-PARITY-FIFTH-PASS-B9D7E3: what a player who leaves takes along in CUSA00062 1.00 and CUSA04430: the game''s own function of each boot image with the port''s hook, beside 1.06''s own code, and refused on other code; a check per changed copy', 19)
    , @('aln-online-status-tests', 'network status box: states, colours, persistent text, texts per language, script patch per build')
    , @('aln-custom-value-guard-tests', 'ALN-C94WCH: the Stated custom-value destroy guard makes a destroy for an already absent value a no-op, leaves create, update, an existing value and a missing end sentinel untouched, and the guard needs room for the production hook stub')
)
Add-Suite $s 'python' 'tests\custom_value_guard_static_tests.py' 'ALN-C94WCH: the Stated custom-value manager in every prepared executable: the command load, manager frame slot, lookup node load and safe getter end-sentinel check match src/custom_value_guard.c, the faulting load is still inside the unchecked destroy branch, and a build whose code changed is refused'

$s = 'Cheats'
Add-Exes $s @(, @('aln-cheats-tests', 'cheat list: Infinite Health, Infinite Ammo, Infinite Rush, Fast Cooldowns, Movement Speed (Off, 2x, 4x), Damage Multiplier (up to 100x), No Clip (ALN-NOCLIP: Off by default, session only: the launcher''s choice reaches the game started by Play in the same process or as the game process''s argument, never under Online Play, never written to alienation.ini, never forwarded from an old command line, Off at every new program start; its F10 and Options row, no marker while playing (J5Q8N), the FPS counter kept), Stealth Mode (all builds: enemy sight ignores local humans), every cheat Off by default, invalid or removed saved values (Movement 6x/10x, No Reload, Infinite Grenades, Experience Multiplier) Off or ignored; the one-shot actions Add 10 Ability Points, Level Up (+1 Level) and Add XP Multiplier (+1x), taken once per press and refused without a verified hook or under Online Play, never saved: one press is one request taken once, cleared on a start and when the menu closes, never saved, refused without a verified hook or under Online Play; F10 and Options rows in Dragon order with actions after Fast Cooldowns, then Damage Multiplier, Movement Speed and No Clip (J5Q8N), each row keeping its own cheat and the launcher keeping its order; F10 changes session-only; F1 and F10 never open together; Online Play from the settings or ALN_ONLINE turns every cheat Off and F10 into a notice; ALN-GNXP8B: the Options menu header with the capture row', 500))

Add-Exes $s @(, @('aln-script-hook-tests', 'Stated bytecode cheat hooks: every registered cheat and action has a mapped site in every supported build (the inventory, not a hardcoded mask, is the source of truth); per-build site tables (health, experience bank, rush timer, weapon magazine, locomotion speed, equipment refill, ability charge, XP tick, level check, ability point counts, enemy HP step, stealth) verify exact, unique, on an instruction boundary and distinct, the name table within its total count; names compared as VM heap strings; the handler acts only for a local human AN.Player.Player_Character (slots 0 to 3) or a weapon it owns, resumes the original opcode and does nothing under Online Play; equipment refill faster but capped per second of game time and the ability charge filled over half a second of game time, the same at 30 and 60 FPS gameplay (the previous per-frame cap and step fail it), filled to exactly 1.0 only while charging; Level Up meets the game threshold once, not at the cap and not twice for one press; Add 10 Ability Points adds 5 per tree to the HUD cache and to every later count; Add XP Multiplier raises the game''s own `_money.pocket_multiplier` to the next whole number (the HUD and the XP award read that same field; the cap rises with it; once per local human; pocket mode refused; no host-side multiplication); Damage multiplies only the HP loss of an enemy hit whose attacker resolves to a local human (gun, grenade, ability), lethal in one hit, never enemy, hazard, remote player, unresolved or player targets; traps of the real blocks resolve to their own site; the table stub sends the trap opcode itself to the original handler; ALN-A7D392: Movement Speed Off, 2x and 4x in any order and while moving give the games own factor times the multiplier, never compounded, per local player, nothing Online; the transition line once per change; No Clip measures walking at any multiplier per unit of the games factor (alienation_262: never measured at 2x, the free-movement base at Off), follows an ended boost and slowing armor, and both cheats off in either order give normal walking; INV-J8E563: Network_Manager''s add_online_mission observer on the real 1.06 site only reads: the game''s push runs on an unchanged stack whatever the values are', 300))

$s = 'Cheats Stealth'
Add-Suite $s 'exe' 'aln-script-hook-tests' 'Stealth Mode: the player stealth update site in all three builds verifies, survives Exit Game and traps in the stream, then overrides `_stealth.invisible` only for local humans, never for remote players, other machines, non-bool values or under Online Play; the same field is what the enemy sight filters read' @{ Args = @('--stealth'); Label = ' (--stealth)'; MinChecks = 60 }

$s = 'Cheats No Clip'
Add-Suite $s 'exe' 'aln-script-hook-tests' 'ALN-NOCLIP: No Clip through the real trap handlers on the player''s free-movement handler (`wallhack`) and its ground probe, in a world model with floors, a ramp, stairs, a thick wall the probe does not see, a ground-layer crate stack, a pit, a ground-layer train and a 20 high wall, a hole and the level edge, the handler''s own speed ramp and step (10 * delta_t * move_speed * ramp), and a body that floors hold and walls stop (a keyframed body gets no floor and sinks: the alienation_223 mechanism, which the model reproduces): Off, walls and floors hold; On, the stick moves the character through the wall both ways on the floor, never above or below it, the rigid body never touched; M4V8Q (alienation_233): free movement at the character''s measured walking speed for every stick strength at 30, 60 and 120 FPS (the handler''s ramp divided out), steady at the handler''s base when nothing was measured, the walking speed measured only from steady normal movement; the crate stack, the pit, the train and the wall crossed at the character''s own height, never climbed or dropped into, stairs and the ramp followed gradually; a hole and the level edge hold the character on the last ground with the marker kept there; Off inside the crate stack, the train or the wall or over the pit returns first to the last spot the body held on ground at its height; Off inside a wall the probe does not see (thrown out or stuck) restores the last spot that held, then the enable spot when that one cannot hold the body, only at its height, then watches it again; the real handler''s step, ramp and probe in all three builds; these scenarios fail against the previous controller; K7M3V (alienation_234): free movement''s own fall_through drop (1.06, KR: a 10 unit teleport after every placement over a pit trigger) skipped while No Clip moves Player 1, a solver push down while crossing the train undone in place by the next placement, R6H9T (alienation_235): the body read a physics step after each placement a steady 0.50 to 0.58 under the held height for 3 s over a pit at Movement Speed 1x, 2x and 4x is one step of a steady speed, not a fall: the crossing goes on with no return and no marker reset (fails against the K7M3V controller), Off over the pit still returns first to the last ground; the character goes back to the last safe ground only when the body gets 0.5 further under than its least offset since it went under (a fall), checked every 0.5 s, a long frame never counts, one line for the steady offset and one for the fall with the held height, the body, both offsets and the ground; No Clip with Movement Speed Off, 2x and 4x at 30, 60 and 120 FPS and partial and full stick moves the measured walking speed times the multiplier, changed at once in both directions, steady for 3 s, the same after Off and On at 4x, and walking at 2x or 4x is never measured as the base; Movement Speed in each prepared build reaches beh_vel and the routine that calls rigidbody_set_vel; the real fall-through branch and its teleport in 1.06 and KR, none in 1.00; these scenarios fail against the M4V8Q controller; the alienation_223 sequence; under the ground while on is put back; rapid toggling; death, vehicle, climb, vault, grab, ragdoll, drop pod and teleport; level change and a second machine; Player 1 only; invalid coordinates and probe values refused; the real scripts of all three builds as the game loads them: the loader''s walk meets exactly the original native calls, so alienation_229''s rewrite of the getv wallhack operand (09 47 47) cannot happen, and the sites that would move that walk are trapped live after the first trap (fails with every trap in the stream, as before); movement reports; the flow counts (block entered, marker stores that move it, probes, hits, accepted placements) on every free-movement frame; the one snapshot line after movement blocked naming the stage that stops the character, only from what the counts show: alienation_227 (every checkpoint hands the interpreter its original opcode with registers, VM stack and PC untouched, On and Off; a checkpoint counts its arrival before reading the stack; execution ending before getv, true or eq names that instruction; the live bytes compared with the patched script), alienation_226 (no count at either checkpoint is ENTRY_NOT_OBSERVED, never CONDITION_FALSE; a false test that ran counts skips; checkpoints run only by another machine; checkpoints not trapped), alienation_225 (the block''s own test never passing, the block stopping before its marker store, another machine never counted) and alienation_224 (a solid pushing the placed body back, a request the physics sync never applies, an unreadable body); the body native and its failures; the manual ground reset (LB + RB on Player 1''s controller or Home on the keyboard, once per press with release debounce, Home left to Visual Diagnostics when it owns that key): under a crate''s top and high above the floor the next probe places the character on that ground with its horizontal position, the marker and held height follow, a stale fall is cleared, and no ground leaves the character alone without queueing the last good spot; Online Play; site tables; the real wallhack handler, ground branch and its two paths in all three builds' @{ Args = @('--noclip'); Label = ' (--noclip)'; MinChecks = 6000 }

$s = 'Cheats 4-player local co-op'
Add-Suite $s 'exe' 'aln-script-hook-tests' 'Local slots 1-4 on the real trap handlers: Health, Ammo, Rush, Fast Cooldowns, Movement Speed and Damage reach every local human, never AI, remote, enemy, empty or unreadable players; Level Up and Add XP Multiplier delivered once per slot in any order, level cap, stale slots; Add 10 Ability Points Player 1 only; Online lockout, also mid-round' @{ Args = @('--coop'); Label = ' (--coop)'; MinChecks = 500 }
Add-Suite $s 'exe' 'aln-cheats-tests' 'Local slot model, action round and observed-slot rules, ALN_ONLINE and the saved Online setting lock the runtime' @{ Args = @('--coop'); Label = ' (--coop)'; MinChecks = 100 }

$s = 'Save data'
Add-Exes $s @(, @('aln-savedata-tests', 'save create, overwrite, recovery, profile isolation, four local users mounted at once; a failed mount logs one line with the save name (printable, invalid names withheld), call, error, mode, reason and host error, keeps the error the game gets, and a successful mount logs no failure; ALN-VECBNJ: on a controlled clock a 5 s fsync gives one summary line per save (operation, total, slowest phase, mount, game, commit, lock wait, files, bytes; no contents, no paths), the watchdog''s report names the phase it is stuck in and never waits for the save lock, twenty repeated saves commit once each, a mount names its time only from 250 ms, a failed file sync keeps the previous save and reports it, a failed swap is finished by a later mount, two threads contending for the save lock both finish with the wait measured, the save APIs mark the calling guest thread only while inside; a save another game version wrote last is kept beside it before this one writes it, hidden from the game; the test root guard refuses empty, relative, dot, .git, .claude, repository, parent, build folder and junction or link paths', 430))
Add-Exes $s @(, @('aln-save-builds-tests', 'COMPLETE-BUILD-PARITY-THIRD-PASS-E8B4C2: CUSA00062 1.00 and 1.06 on one save through the real save layer: each build finds its own characters after any change of build, a hundred changes, CUSA04430 by itself, progress made in the older build, deletions, hardcore, ten characters, marked, recovered and unknown ones, damaged, cut and old copies, a full disk, a read-only file, a stop at every step, two games at once, older and newer versions of the port; made-up saves in a temporary folder; a check per changed copy', 84))
Add-Exes $s @(, @('aln-shared-profile-tests', 'POST-030: several games of one profile, each a process of its own: saves, deletions and the integrity record take turns; a game killed, refused or failing at any step loses nothing of another; a mark outlives a game that ends without its turn; folders without a lock, links, programs without the lock and kept copies; calls that are interrupted each time; a check per changed copy', 79))
Add-Exes $s @(, @('aln-load-exec-tests', 'RELEASE-040: a game that ends itself through sceSystemServiceLoadExec, in a process of its own and through the port''s own end: a save in progress and its marks are finished before the log is closed, with two ends at once and with Online Play; a save that hangs does not stop the end and leaves the last save whole; a mark that waited for its file, and another game''s use of the record; the online protocol announced for the parts of its scripts a game got; a check per changed copy', 14))
Add-Exes $s @(, @('aln-stall-diag-tests', 'ALN-VECBNJ: the stall watchdog over the real save data layer on a controlled clock: an hour of steady flips prints nothing, a stall inside a 6 s save commit gives one snapshot naming the game thread in save data unmount, the file sync phase and an idle GPU, a stall while the GPU builds pipelines during combat names the busy GPU side and no save, every stall reports when flips resume and how long they stopped, six snapshots at most and nothing after, each snapshot six lines plus its end; ALN-8EWF87: a flip event queue wait that times out after 2.4 s with no guest flip reports at once from the waiting thread (VideoOut state, GPU progress, thread waits) before the game''s own assertion can stop it; short waits, a wait during which a flip arrived, another queue and waits before the first flip report nothing; two reports at most', 30))

$s = 'DLC'
Add-Exes $s @(, @('aln-content-tests', 'DLC runtime: 19 add-ons, enumeration bounds, per-label lookup, mounts, remount idempotence, read-only, traversal, quiet queries and saves unchanged', 100))
Add-Suite $s 'exe' 'aln-content-tests' 'DLC runtime with zero add-ons' @{ Args = @('--empty'); Label = ' (no DLC)'; MinChecks = 10 }
Add-Suite $s 'exe' 'aln-content-tests' 'DLC runtime with one add-on' @{ Args = @('--one'); Label = ' (1 DLC)'; MinChecks = 15 }
Add-Suite $s 'exe' 'aln-content-tests' 'DLC runtime at the 256 add-on limit' @{ Args = @('--limit'); Label = ' (256 DLC)'; MinChecks = 250 }
Add-Suite $s 'exe' 'aln-content-tests' 'DLC runtime survives a full system-event queue' @{ Args = @('--queue-full'); Label = ' (queue full)'; MinChecks = 100 }
Add-Suite $s 'exe' 'aln-addon-install-tests' 'DLC catalog (18 add-ons with Commando Voice, 3 bundles refused), launcher list equal to what the runtime registers (uncatalogued folders such as ANCOMMSMSGPACK01 never active), damaged packages and a held file refused without a change, unknown-DLC diagnostics, staging/idempotence, folder batch, safe removal, SupportedBuilds/language parity, startup logging, launcher DLC page contract and optional real packages' @{ DlcPackages = $true; MinChecks = 200 }

$s = 'Local multiplayer'
Add-Exes $s @(, @('aln-local-pad-tests', 'one to four virtual gamepads: FIX-A9C382 PadTrace on by default (batched button changes with time, process, device and focus, no line while unchanged, bursts bounded); user and pad mapping, join order, disconnect, reconnect, slot reuse, fifth refused; Issue #2: left stick diagonals keep both axes (every direction, half and asymmetric deflection, dead zone edge, 10,000 held samples, X/Y event order, 45 degree circle, players 1 and 2) and keyboard stick keys; mouse aiming fills only a centred right stick of player 1, its left button is R2 and its right button R1; PadDiag log lines: controller metadata, bounded left-stick capture classifying stable, source-side and guest-side alternation, no log spam over 10,000 reads, per-pad isolation and reset; user gamecontrollerdb.txt in fresh processes on real SDL virtual joysticks: a missing file is silent, an unreadable or mapping-less file is one concise line and startup goes on, a valid file turns unmapped joysticks into gamepads before the first enumeration and loads once, players 1 to 4 take them in slot order, SDL_GAMECONTROLLERCONFIG keeps priority for its GUID, a repeated GUID takes the later line, read-only and unreadable files; joysticks without a mapping are logged once per connection (second joystick, reconnect, connect cycles, control characters, no VID:PID, 20 at once: 16 lines and none per scan) and never for mapped pads; Issue #1: the Options menu controller shortcut through the real pad layer for every choice: single buttons and other pairs reach the game, the complete chord is hidden per controller and each button until released (no phantom press after a partial release or after the menu closes), L3 + R3 reach the game under another choice or Off, two controllers never combine, an unplugged controller''s slot forgets it; No Clip''s manual ground reset through the same pad layer: Player 1''s LB + RB asks once per press and is hidden only after No Clip accepts it, each button until released, individual shoulders and other controllers untouched, No Clip off passes the chord through, Home asks once and yields to Visual Diagnostics when it owns the key', 80000))

$s = 'Online multiplayer'
Add-Exes $s @(
    , @('aln-np-tests', 'local NP identity, account checks and network state')
    , @('aln-online-view-tests', 'launcher Online page model: connection status, friends, invitations, public rooms; INV-N8F247: Find Invasion lists only the squads Invade can be chosen for, in list order, with their own rooms and hosts, and never picks one')
    , @('aln-rankings-tests', 'RNK-B7E429: launcher Rankings page model: the 14 boards of the original Leaderboard screen (Ark Ship normal and hardcore by squad type, Invasion Invasion and Defense), request bodies and keys, Worker answers parsed (country average XP sorted by ratio then country, Ark Ship and Invasion pages, own rank, Friends Only place, leagues with zones and 16-bit regions, own standing), empty and malformed answers rejected, pagination, the round countdown from the server clock and a monotonic local clock, formatting, and the request cache (one request in flight, a late answer never fills another key, timeout, one retry, the service''s pause, refusal, refresh, bounded keys; RNK-C8F517: medals for places 1 to 3, summary card columns, filter flow lines, the league side-by-side width and its 70 % share, integrity tones)')
    , @('aln-unx-tests', 'UNX-8F3C71: the original UNX wire protocol (AES-256-CTR frames, typed values, the game''s own ping frame), the request router (supported, refused, unreachable), the virtual endpoint on a fake lobby (offline refusal, no blocking send, abort, server close), save parsing and per-character integrity marks (never cleared, unknown is never clean, cheating sessions mark only changed characters, an unreadable store is left alone), UNX-6E2B91: the assignment refresh at the rotation boundary (UTC time parsing, the bounded retry schedule, a duplicate list ignored, a failed Worker costs no connection, the bountiesUpdated event over the virtual endpoint without a new request)')
    , @('aln-abi-probe-tests', 'ALN-VLP793-ALN-ZLYNBF: NVIDIA 621.1 (RTX 5070) and 621.47 (RTX 2060 SUPER) pipeline binary ABI crash; the foreign-call probe restores and names every callee-saved register a driver call changed (the reported rdi=0/1, rbx and r15 included), the defective direct call leaves rdi=0/1 and the corrected call reads the caller''s key at +0xdd8, stack alignment and shadow space, driver version decoding, pipeline binary capability and extension negotiation for NVIDIA, AMD and Intel, the production guard''s ordering before queues and allocator, its runtime behaviour independent of driver version, GPU model, process mode and overlay, its off reason and cleanup; a well-behaved call reports nothing')
    , @('aln-score-tests', 'UNX-A6E418: the NpScore library on a fake Worker: entry layouts at the offsets the game reads, nothing written outside the requested entries, the request lifecycle (pending, finished, aborted), empty boards, a score that is not better, refusals, friends and own-entry queries')
)
Add-Suite $s 'python' 'tests\unx_static_tests.py' 'ALN-8SBSF3: the original Join_Invite World Level refusal (key, text, WRONG_WORLD_LEVEL field and Menu_Join_Invite entry) in every prepared build; UNX-8F3C71: the original connection key, the client''s own ping frame, the PSN client id and the field-name hashes of src\unx\unx_names.inc against all three prepared builds'' executables and Stated blocks; UNX-C7E591: the world level checks in front of the Assignments tab, its entry and its getBounties request found independently of the patch table in every build, the offered enemies and weapon classes named by every build''s Assignments screen, and the early unlock kept out of the cheat and integrity code; INV-F9C327: every UNX field name src\unx looks up is listed, and the rule that skips the Battles map''s room search while UNX is online is found independently and equals the patch table; INV-W3A728: all five places of every build that send startViewingOnlineMissions set matchmaking_value and world_level; INV-T7B492: the map start and Network_Manager Scan rule tests that choose between UNX online missions and the room search are found independently in every build and equal the patch table'
Add-Suite $s 'python' 'tests\ranking_resource_tests.py' 'RNK-A9D672: the Ark Ship board a score goes to (hardcore offset 6 plus the squad index, armor 0/1/2 for one player), the Invasion boards 12 and 13 and the screen''s table names in every prepared build''s Stated block, and the nine league tier names of each build''s English localization (BRONZE to ELITE in 1.06, RECRUIT to ELITE in KR) against the launcher''s table'
Add-Suite $s 'python' 'tests\country_map_static_tests.py' 'FIX-D9C471: the original Country map in every prepared build: the 60-entry script list against src\net\countries.cpp and the localization keys, the pixel value as the list index, the ranking match by code, the render script''s read of the material target, the engine''s position to texel conversion at every render size, and the port''s texel readback wiring'
Add-Suite $s 'python' 'tests\hosting_static_tests.py' 'INV-F6A283: every Hosting Preferences site of src/script_hook.cpp (the restore of the saved options into the selected mission, the squad message built from them in 1.06 and KR, the stores of the player''s own changes) once, on a setf, named by invasion_allowed, is_private or friends_only and surrounded by the instructions the handlers rely on in every prepared build''s Stated block; the Invite Only transition that clears invasion, the Data.game_mode test and the host''s refusal strings; the runtime, stream and loader wiring'
Add-Suite $s 'python' 'tests\invasion_static_tests.py' 'INV-D8C742: the invader-join site (setvar join_game_invader) of src/script_hook.cpp once, on an instruction and named by the same hashes in every prepared build''s Stated block, the host''s own admission strings (the invasion-not-allowed refusal only in 1.06 and KR), the [INVASION/DEFENSE] score submission, and the Worker and runtime refusal codes in agreement; INV-P8D641: the run_game copy of the mission that receives the game''s own Invade flag and the observed native steps (menu join requests, Game_Init invade test, host admission and refusals, host_permission result, kill counters and deaths) exact, unique and on their instruction in every prepared build; INV-J8E563: Network_Manager''s add_online_mission observer is the one push after the print of a listed room in each build, with the mission and the room owner read next; INV-K9D472: add_online_mission''s mission is read by Type, id, LEVEL_NAME and invasion_allowed after the site and base_type and base_id are only stored on the listing it derives'
Add-ShellSuites $s 'tests\online_instance_tests.ps1' 'online instance script (static)'
Add-MissingShells $s 'online instance script'
Add-Suite $s 'hle' 'aln-incident-upload-tests' 'ALN-YB9NZA: the launcher uploads a report and its crash dump under one Report ID on a loopback lobby; log-only, unsendable dump, resumed retry and receipt guard; a dump changed before filing or before a retry is not sent; Lote 11: a test request asked through the lobby''s /admin API and answered by the launcher code (no request yet, wrong receipt, first answer final, safe retry, already answered, new revision, lost reply recovered by the next check, dashboard shows the same answer, deleted report); R11H8M: downgrade and upgrade through the old My reports code with the lobby asking, answering, asking again and fixing, receipt still valid'
Add-Suite $s 'hle' 'aln-online-hle-tests' 'Matching2 rooms of 2, 3 and 4 players with a full mesh of peers, four-player invitations, launcher Accept and play, sessions, relay and DGRAM_P2P on a loopback lobby; ALN-YB9NZA: the game joining a squad already in a mission'
Add-Suite $s 'hle' 'aln-online-hle-tests' 'ALN-8SBSF3: the game''s World Level in the Matching2 room world: World Level 1 stays 0 through create, response, external list and session data, World Level 2 stays separate in search, a level change updates the room and leaving/recreating publishes the new level' @{ Args = @('--world-level'); Label = ' (--world-level)' }
Add-Suite $s 'hle' 'aln-bugreports04-xp-tests' 'BugReports04 (ALN-Q9NHM3): the XP of a finished mission from the scripts of each prepared build, before and after every script patch of a game start, over the UNX connection to the Worker of a loopback lobby and back in the league: every XP the scripts can add up, the 17 submissions of the report on the Worker of 0.3.0 and on this one, a mission refused four times, answers that never came with crossing resends and a new connection, unverified and modified characters, squads of one to four, a replaced lobby socket with this client and the one of 0.3.0, a change of the character before a resend; which mission and character a resend belongs to, with 19 counter-proofs' @{ Mutations = 19 }
Add-Suite $s 'hle' 'aln-bugreports07-league-xp-tests' 'BugReports07 (ALN-B2J5JN): the whole league XP from the Worker of a loopback lobby over the UNX connection and the Router into the League row''s own code and number formatting of each prepared build, before and after every script patch of a game start: the four sums of the report, every total up to 2^53 - 1 in every language, the clients and Workers of 0.3.0 and before this version, broken rows; the XP of a row stays clear of the name, the flag and the place in every font of the game, new and counted up after a mission, with ten players and at seven resolutions'
Add-Suite $s 'hle' 'aln-league-parity-tests' 'COMPLETE-GAME-BUILD-PARITY-A7E9C4: the Leagues of the three builds: the game''s own login, rankings tabs, mission summary, League screen and map run with and without the port''s patch; the leagues open in every build, no other setting is switched on, the open screen asks at once and every minute at 20 to 240 FPS, the map keeps its new World Level or battleship; players of the three builds in one group of a loopback lobby with XP above 32 bits, a new connection, characters with cheats and a lost server; a check per changed copy of the patch'
Add-Suite $s 'hle' 'aln-integrity-amnesty-worker-tests' 'character integrity: the same on its whole way in each build: the integrity record, the UNX connection and a lobby running the Worker: missions with the mark do not count, those after the update do, a cheat afterwards stays, with old records, a new installation, a second computer, clients of 0.3.0, lost answers, missions paused from 1 second to 12 hours during the recovery with their scores, the old record put back, version 0.3.0 again, and a cheat while the Worker answers'

$s = 'Online Worker'
Add-Suite $s 'node' 'server\lobby (npm test)' 'the whole Worker suite (ALN-8SBSF3: room world 0 is World Level 1, world 1 is World Level 2, older rooms are corrected from attribute 0x4f, a level change updates the room and sessions stay opaque; ALN-E6B429: 128 KiB log_text in UTF-8 bytes, 288 Ki character frame for incident.file only, 0.2.1 64 KiB reports, exact 65535/65536/65537 and 131071/131072 byte payloads stored and downloaded byte for byte, one byte above 128 KiB refused without truncation, the serialized frame measured apart from the log byte limit, oversized and malformed frames refused; ALN-YB9NZA: crash dump upload, storage, admin metadata and download; Lote 11: Awaiting player test, incident.feedback with receipt, revision, first answer final, stale and already answered, its own rate limit, additive migration of old status rows, delete removes the answer, dashboard Player feedback column, filter, detail and New count): protocol, friends, rooms, sessions, relay, edge and ingress abuse protection, hibernation, write budgets, diagnostics, admin data (in memory, no network)'
Add-Suite $s 'node' 'server\lobby admin page' 'ALN-ADMINNAV: Bugs list columns, status and feedback badges, grouped filters, Back to report list returning to the exact row with page, list and sideways scroll, filters kept, after Save status, a report hidden by its filter, deleted or gone after Refresh, keyboard focus, sign out, unchanged admin API and Dashboard; with the existing dashboard and report tests' @{ Files = @('test/admin_nav.test.js', 'test/dashboard.test.js', 'test/incidents.test.js') }
Add-Suite $s 'check' 'Worker protection wiring' 'every abuse-protection test file exists and npm test runs them; limiter binding, unique namespace, ping auto-response and edge gate in the sources' @{ Run = 'Test-WorkerWiring' }
# The Wrangler already installed, as its JavaScript entry point, or $null; never installs one.
function Get-WranglerScript {
    $command = Get-Command wrangler -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $command) { return $null }
    $script = Join-Path (Split-Path -Parent $command.Source) 'node_modules\wrangler\bin\wrangler.js'
    if (Test-Path -LiteralPath $script -PathType Leaf) { return $script }
    return $null
}
if (Get-WranglerScript) {
    Add-Suite $s 'check' 'Worker on workerd (Durable Object SQLite)' 'R11H8M: wrangler dev --local from copies in a temporary folder: reports filed on the Worker before Lote 11 (3a255ef) migrate to this one, keep every field and status, take a test answer (safe retry, already answered, stale, wrong receipt), survive two restarts and a delete; the Wrangler configuration of this PC is untouched' @{ Run = 'Test-WorkerDurableObject' }
} else {
    Add-NotRun $s 'Worker on workerd (Durable Object SQLite)' 'Wrangler installed on this PC (npm install -g wrangler); nothing is installed for you'
}

$s = 'Packaging and install'
Add-Suite $s 'exe' 'aln-game-install-tests' 'Install game and Reinstall game (PKG, external extracted folder, game\extracted and game\prepared sources) and Install update: EUR base and 1.06, complete package, ASIA/KR base, refusals, staging/backup/image/ancestor overlap and unsafe destination paths; ALN-R8P4L: version management (a ready complete 1.06 behind an active 1.00 is activated by Install update, replaced only when confirmed, switching versions copies nothing, Remove update only with a ready base, interrupted swaps put back, locked files, DLC follows the active version, saves and DLC kept); ALN-ISSUE15: synthetic fixtures shared with RecompLauncher setup (tests\install_fixtures.h)' @{ Packages = $true }
Add-Suite $s 'exe' 'aln-issue27-game-install-tests' 'issue #27: the production installer on synthetic packages and extracted games of the three builds: home, data folder and source behind links as on Fedora Atomic, hidden overlaps, linked, foreign, unreadable and read-only folders, every interruption with the earlier game put back, the data folder of an AppImage, a plain program and RecompLauncher, RecompLauncher''s setup step behind links and its data folder kept apart from the program''s, the answers of file dialogs, the messages and the log lines, installations and add-ons of earlier versions with the player''s files in them, damaged lists of installed files; changed copies of the installer have to be noticed' @{ MinChecks = 6300 }
Add-Suite $s 'exe' 'aln-build-diagnostics-tests' 'unsupported builds (D10B7C): identification, SELF/ELF layout, modules and the in-memory image, production locators and verifiers on synthetic images, stream.dat blocks and bytecode, safe reads (links, traversal, limits, cancel), the report through Bug Report, refusal without writing; the prepared builds and real packages as positive controls' @{ Packages = $true }
Add-Suite $s 'exe' 'aln-update-tests' 'updater (no network); a link planted in the staging folder, or a file already in it, never receives an archive file and fails the staging checks; address policy: hosts, ports, user info and dot segments that would leave the release prefix; ALN-ISSUE15: recomplauncher.json accepted at the release root only, the repository manifest staged unchanged, installed with saves and settings kept'
Add-Suite $s 'exe' 'aln-update-network-tests' 'Q8M4Z launcher responsiveness: the stale update workspace cleanup runs off the caller''s thread (a slow one never delays the controller built before the launcher''s first frame), is joined and stopped with the controller (nothing removed after it is destroyed) and an exception in it ends nothing and still removes only stale trg-update-* folders of an isolated temporary root; updater on a loopback server: no release yet (404), failures, stalls, redirects, retries, production address and asset names; transient and final statuses without automatic retry, Content-Length (exact, missing, short, chunked, cut) and byte limits, silent and dripping servers against the total timeout, cancel and controller teardown mid-transfer, .part never replacing the previous file, caller headers kept from other origins, large redirect bodies; Linux: curl ignores .curlrc, curl exit 0 without an HTTP status refused, poll() errors and interruptions with curl killed and reaped, private workspace'
Add-Suite $s 'exe' 'aln-update-helper-tests' 'update helper'
Add-Suite $s 'python' 'tests\release_contract_tests.py' 'one version source, updater address and asset names, desktop entry, AppStream metadata, packager lists and compiled-in licence texts, LGPL FFmpeg pin, release notes (ALN-ISSUE15: packagers changed); the packager that runs in UbuntuBuild'
Add-Suite $s 'python' 'tests\release_config_tests.py' 'official packagers (Windows, and Linux in UbuntuBuild) build Release and keep the RelWithDebInfo development default; CMakeLists.txt sets Release to the tested -O2 -g -DNDEBUG with fixed debug paths and never -O3; the Release gate rejects the wrong configuration, another optimization level, no -g, unfixed debug paths and pending work (the shell gate is exercised on Linux)'
Add-Suite $s 'script' 'tests\release_config_tests.ps1' 'the Release packaging gate: the CMake cache, compiler/linker commands and pending work decide; RelWithDebInfo, stale builds, -O3 or another optimization level, a build without -g or without fixed debug paths, and Windows compile commands without -fstack-protector-strong are refused; the release check''s PE protections (ASLR, DEP, high-entropy ASLR where required, GUI subsystem, asInvoker in the game''s manifest, no writable and executable section) and the game staged without a debug link, debug sections, COFF string table or data after its sections' @{ Host = $hostShell }
Add-Suite $s 'script' 'tools\test-release-check.ps1' 'release checker: a clean folder and ZIP pass; game data, player data, logs, updater leftovers, missing licence files, debug markers and local paths are refused; ALN-ISSUE15: recomplauncher.json required at the root (folder and ZIP), the repository copy byte for byte, format 1, no other JSON' @{ Host = $hostShell }
Add-Suite $s 'script' 'tests\release040_tests.ps1' 'version 0.4.0 from the CMake project alone, the names the packagers and the release checker derive from it, the public release notes and README without private ids, tool credits or machine paths, each noticed when wrong, and the release contract' @{ Host = $hostShell }
Add-Suite $s 'script' 'tests\release_inputs_tests.ps1' 'reviewed AppImage runtime: the pinned runtime from the cache or an import (UbuntuBuild store), never another file; same pins and patch as the sibling ports' @{ Host = $hostShell }
Add-Suite $s 'script' 'tests\ubuntubuild_tests.ps1' 'UbuntuBuild integration on copied trees with a fake wsl.exe, ub-run and network: detection, chosen distribution without fallback, arguments, exit codes, spaces and Unicode, shared cache (valid, missing, damaged, empty, interrupted, simultaneous), runtime SHA-256 and manifest contract, release mirror, protected shared environment, glibc baseline, Bash and PowerShell syntax, LF endings; runs tests\ubuntubuild_tests.sh in MSYS2 or Git bash' @{ Host = $hostShell; Title = 'UbuntuBuild integration' }

$s = 'RecompLauncher'
Add-Suite $s 'exe' 'aln-recomplauncher-tests' 'ALN-ISSUE15: data folder from RECOMPLAUNCHER_DATA (validated, refused when unusable, native folders unchanged without it), headless setup through the production installer (base, complete package, optional update, extracted folder, ALN-R8P4L: an inactive complete package activated by the update step, refusals, failure and cancellation keep the installed game, nothing in the release folder), settings round trip, built-in updater off under RecompLauncher; ALN-FPS-UI: the manifest''s Frame rate choices store both keys exactly as the launcher does, and RecompLauncher''s reading of older files (a missing key from the manifest defaults) picks the choice the launcher shows, or Custom in both'
Add-Suite $s 'python' 'tests\recomplauncher_manifest_tests.py' 'ALN-ISSUE15: recomplauncher.json against the format 1 schema (cache\recomplauncher) and this repository: programs, inputs, setup and Play arguments, alienation.ini keys and values; ALN-FPS-UI: one Frame rate setting with the launcher''s labels, order and both keys of each choice, defaults equal to the game''s (gameplay 30, frame_rate 60), no Gameplay frame rate control; save allowlist, requirements, Windows ZIP and AppImage placement (always, the repository copy); K7R2M: the v0.1.0/v0.1.1 updaters (git tags) refuse only the manifest of the release ZIP, in staging, and v0.2.0 accepts it'

if ($Release) {
    $s = 'Release artifacts'
    Add-Suite $s 'check' 'Windows package' 'dist\ folder verified again, ZIP entries equal to it, .zip.sha256 matches' @{ Run = 'Test-WindowsRelease' }
    Add-Suite $s 'check' 'Linux AppImage' 'AppImage type 2 header, .AppImage.sha256 matches, symbols kept outside' @{ Run = 'Test-LinuxRelease' }
} else {
    Add-NotRun 'Release artifacts' 'Windows package and Linux AppImage in dist' 'run tools\package-release.ps1, then tools\test.ps1 -Release'
}

$s = 'Final static checks'
Add-Suite $s 'script' 'tests\gate_tests.ps1' 'ValidationRunner: this script: parses, derives every path from the repository, runs from any folder, propagates a failing npm test, reports a missing build folder and a filter that matches no suite' @{ Host = $hostShell }
Add-Suite $s 'check' 'repository hygiene' 'no markers, local paths, secrets, logs, saves, game data or build output in tracked or new files' @{ Run = 'Test-Hygiene' }
Add-Suite $s 'check' 'every test is wired in' 'each CMake test target, test script and test source is run by this script or excluded with a reason' @{ Run = 'Test-Coverage' }
Add-Suite $s 'check' 'git diff --check' 'no whitespace errors or conflict markers in the changes, staged or not, nor in new files' @{ Run = 'Test-GitWhitespace' }
Add-Suite $s 'check' 'working tree unchanged' 'the run changed no tracked or untracked file and no staged change' @{ Run = 'Test-TreeUnchanged' }

# Test targets the CMake generator may define that this Windows script deliberately does not run.
$excludedTargets = @{
    'aln-runtime-tests' = 'Linux only (memory and fiber layers); the Windows counterpart is aln-memory-windows-tests'
    'aln-fault-signal-tests' = 'Linux only (native fault handler ending by its signal); the Windows counterpart is aln-crash-guard-tests'
}

$allSuites = $suites.ToArray()
if ($Filter) {
    $suites = New-Object System.Collections.Generic.List[object] (, @($suites | Where-Object { "$($_.Section) $($_.Name) $($_.Description)" -like "*$Filter*" }))
}
if ($registered) {
    $gameBuilds = $registered.GameBuilds
    $suites = New-Object System.Collections.Generic.List[object]
    foreach ($row in $registered.Suites) {
        $label = (@($row.Arguments | ForEach-Object { " $_" }) -join '') + " ($($row.Platform))"
        $kind = Get-RegisteredKind $row
        $name = $row.Target -replace '^tests/', 'tests\'
        # A test script runs with the interpreters it has in the whole run.
        $interpreters = @(if ($kind -eq 'script') { $allSuites | Where-Object { $_.Name -eq $name } | ForEach-Object { $_.Options['Host'] } } else { $null })
        foreach ($interpreter in $interpreters) {
            $options = @{ Label = $label; Args = $row.Arguments; MinChecks = $row.MinChecks; Mutations = $row.Mutations; Lobby = $row.Lobby; MinTests = $row.MinTests; Builds = $row.Builds; Platform = $row.Platform; Issues = $row.Issues }
            if ($interpreter) { $options['Host'] = $interpreter }
            Add-Suite $row.Platform $kind $name $row.Description $options
        }
    }
}

if ($List) {
    if ($reportName) { Write-Host "${reportName}: $($registered.Title)" }
    elseif ($registered) { foreach ($record in $registered.Issues) { Write-Host "Issue #$($record.Number): $($record.Title)" } }
    foreach ($group in ($suites | Group-Object Section | Sort-Object { $suites.IndexOf($_.Group[0]) })) {
        Write-Host "==> $($group.Name)" -ForegroundColor Cyan
        foreach ($suite in $group.Group) {
            $note = if ($issueNumbers.Count -gt 1) { "[$(Format-IssueNumbers $suite.Options['Issues'])] " }
            Write-Host ('  {0,-44} {1}{2}' -f ($suite.Name + $suite.Options['Label']), $note, $suite.Description)
        }
    }
    Write-Host ("{0} suites" -f $suites.Count)
    exit 0
}
if ($suites.Count -eq 0) {
    Write-Host "No suite matches '$Filter' (one wildcard pattern; -List shows the names)." -ForegroundColor Red
    exit 1
}

# ---------------------------------------------------------------------------------------------------------------------
# Running things
# ---------------------------------------------------------------------------------------------------------------------
. (Join-Path $root 'tests\support\test_temp_dir.ps1')
$fixture = New-TestTempDirectory 'aln-test' $root
$tempDir = $fixture.Path
$oemCodePage = [cultureinfo]::CurrentCulture.TextInfo.OEMCodePage
$ansiCodePage = [cultureinfo]::CurrentCulture.TextInfo.ANSICodePage
$runOwner = [guid]::NewGuid().ToString('N')

# From here on a problem of a shared helper ends the run through its report.
function Stop-Tool([string]$Text) { throw $Text }
function Write-Step([string]$Text) { Write-Validation "==> $Text" }

function ConvertTo-CmdArg([string]$Text) {
    if ($Text -eq '' -or $Text -match '[\s"&|<>^()]') { return '"' + ($Text -replace '"', '""') + '"' }
    return $Text
}

$script:WaitHook = $null
$script:LiveProcess = $null

function Step-Progress { if ($script:WaitHook) { & $script:WaitHook $null } }

# MSYS programs outlive the parents that started them, so taskkill /T misses some. Only what carries this run's mark is ended.
function Stop-MsysOwned {
    $script = 'for s in TERM TERM KILL KILL; do found=$(/usr/bin/grep -lsz -e ^ALN_RUN_OWNER=.*$1 /proc/[0-9]*/environ); [[ -z $found ]] && exit 0; ' +
        'for f in $found; do f=${f#/proc/}; kill -$s ${f%/environ} 2>/dev/null; done; /usr/bin/sleep 0.2; done; exit 0'
    $git = Get-Command git.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    $folders = @(Get-Msys2Root; if ($git) { $up = Split-Path (Split-Path $git.Source); $up; Split-Path $up })
    foreach ($folder in @($folders | Where-Object { $_ })) {
        $bash = Join-Path $folder 'usr\bin\bash.exe'
        if (Test-Path -LiteralPath $bash) { & $bash --norc --noprofile -c $script 'aln-stop' $runOwner 2>&1 | Out-Null }
    }
}

function Stop-LiveProcess {
    $process = $script:LiveProcess
    $script:LiveProcess = $null
    if (-not $process) { return }
    try {
        if ($process.HasExited) { return }
        & taskkill.exe /PID $process.Id /T /F 2>&1 | Out-Null
        $process.WaitForExit(5000) | Out-Null
        Stop-MsysOwned
        Stop-LinuxOwned
    } catch { $null = $_ }
}

# Runs a program with stdout and stderr merged in order into a file, a timeout and no window; returns the exit code and lines.
# While it runs, $script:WaitHook gets the output file every 250 ms, and with -Live the logs get what it wrote. -NoInput
# keeps a program that reads the console, as wsl.exe does, away from it.
function Invoke-Process([string]$File, [string[]]$Arguments = @(), [string]$WorkDir = $root, [int]$TimeoutSec = 900, [switch]$Live, [int]$CodePage = $oemCodePage, [switch]$NoInput) {
    $out = Join-Path $tempDir ('out-{0}.txt' -f [guid]::NewGuid().ToString('N'))
    $command = (@($File) + $Arguments | ForEach-Object { ConvertTo-CmdArg $_ }) -join ' '
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $env:ComSpec
    $info.Arguments = '/d /s /c "{0} > "{1}" 2>&1{2}"' -f $command, $out, $(if ($NoInput) { ' < nul' })
    $info.WorkingDirectory = $WorkDir
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    if ($Live) { Write-Validation "> $command" }
    $reader = New-OutputReader $out $CodePage
    # Only the child carries the mark: Stop-MsysOwned must never find this process.
    $outer = $env:ALN_RUN_OWNER
    $modulePath = $env:PSModulePath
    try {
        # Windows PowerShell loses its own modules with the module path of PowerShell 7.
        if ($PSVersionTable.PSEdition -eq 'Core' -and [IO.Path]::GetFileNameWithoutExtension($File) -eq 'powershell') { $env:PSModulePath = $null }
        $env:ALN_RUN_OWNER = (@($outer, $runOwner) | Where-Object { $_ }) -join ','
        $process = [System.Diagnostics.Process]::Start($info)
    } finally { $env:ALN_RUN_OWNER = $outer; $env:PSModulePath = $modulePath }
    $script:LiveProcess = $process
    $watch = [System.Diagnostics.Stopwatch]::StartNew()
    $timedOut = $false
    try {
        while (-not $process.WaitForExit(250)) {
            if ($watch.Elapsed.TotalSeconds -ge $TimeoutSec) { $timedOut = $true; break }
            if ($Live) { Write-Validation (Read-OutputLines $reader) }
            if ($script:WaitHook) { & $script:WaitHook $out }
        }
    } finally {
        Stop-LiveProcess
        $rest = Read-OutputLines $reader -End
        if ($Live) { Write-Validation $rest }
    }
    $code = if ($timedOut) { 124 } else { $process.ExitCode }
    $process.Dispose()
    Remove-Item -LiteralPath $out -Force -ErrorAction SilentlyContinue
    if ($timedOut) {
        $reader.Lines.Add("TIMEOUT: stopped after $TimeoutSec s")
        if ($Live) { Write-Validation $reader.Lines[$reader.Lines.Count - 1] }
    }
    return [pscustomobject]@{ Code = $code; Lines = $reader.Lines.ToArray(); Cause = ''; Live = [bool]$Live; TimedOut = $timedOut }
}

function New-Result([int]$Code, [string[]]$Lines, [string]$Cause = '') {
    return [pscustomobject]@{ Code = $Code; Lines = @($Lines); Cause = $Cause; Live = $false; TimedOut = $false }
}

$script:VenvPython = $false
function Get-VenvPythonOrNull {
    if ($script:VenvPython -eq $false) {
        $script:VenvPython = $null
        $python = Get-VenvPython
        if ($python) {
            $statement = 'import ' + (@($script:PythonPackages.Keys) -join ', ')
            $probe = Invoke-Process $python @('-I', '-B', '-c', $statement) $root 120
            if ($probe.Code -eq 0) { $script:VenvPython = $python }
        }
    }
    return $script:VenvPython
}

function Get-GitLines([string[]]$Arguments) {
    $result = Invoke-Process 'git' (@('-C', $root) + $Arguments) $root 120
    return $result
}

# --- checks --------------------------------------------------------------------------------------------------------

function Get-MissingGameFiles([string[]]$Builds) {
    foreach ($build in $Builds) {
        foreach ($file in 'eboot.bin', 'stream.dat') {
            if (-not (Test-Path -LiteralPath (Join-Path $root "game\prepared\$build\$file") -PathType Leaf)) { "game\prepared\$build\$file" }
        }
    }
}

function Test-GameData {
    if ($SkipGameData) { return New-Result 0 @('skipped: -SkipGameData, the suites that read game\prepared run without the real builds') }
    $missing = @(Get-MissingGameFiles $gameBuilds)
    if ($missing) {
        return New-Result 1 (@('The prepared game builds these suites read are not installed:') + ($missing | ForEach-Object { "  $_" }) +
            'Install the games from the launcher (Install game...), or run with -SkipGameData to run without them.')
    }
    return New-Result 0 @("$($gameBuilds.Count) builds prepared")
}

function Test-Coverage {
    $problems = New-Object System.Collections.Generic.List[string]
    $runTargets = @($allSuites | Where-Object { $_.Kind -in 'exe', 'hle' } | ForEach-Object { $_.Name })
    $known = @()
    $skipped = @()
    if ($script:NinjaReady) {
        $targets = Invoke-Process 'ninja' @('-C', $buildDir, '-t', 'targets', 'all') $root 120
        if ($targets.Code -ne 0) { return New-Result 1 (@('ninja could not list the targets:') + $targets.Lines) }
        $known = @($targets.Lines | ForEach-Object { if ($_ -match '^(aln-[A-Za-z0-9-]+-tests):') { $Matches[1] } } | Sort-Object -Unique)
    } else {
        $skipped = @('skipped: no configured build folder or toolchain, so the CMake test targets were not compared (tools\build.ps1 configures it)')
    }
    foreach ($target in $known) {
        if ($runTargets -notcontains $target -and -not $excludedTargets.ContainsKey($target)) {
            $problems.Add("test target $target is not run by tools\test.ps1 (add it, or exclude it with a reason)")
        }
    }
    $listed = @($allSuites | ForEach-Object { $_.Name })
    foreach ($file in @(Get-ChildItem -LiteralPath (Join-Path $root 'tests') -File | Where-Object { $_.Extension -in '.py', '.ps1' })) {
        if ($listed -notcontains "tests\$($file.Name)") { $problems.Add("tests\$($file.Name) is not run by tools\test.ps1") }
    }
    $cmake = (@('CMakeLists.txt', 'launcher\CMakeLists.txt', 'gpu\CMakeLists.txt') | ForEach-Object { Get-Content -Raw -LiteralPath (Join-Path $root $_) }) -join "`n"
    foreach ($file in @(Get-ChildItem -LiteralPath (Join-Path $root 'tests') -File | Where-Object { $_.Name -match '_tests\.(c|cpp)$' })) {
        if (-not $cmake.Contains("tests/$($file.Name)")) { $problems.Add("tests\$($file.Name) belongs to no CMake test target") }
    }
    if ($problems.Count) { return New-Result 1 @($problems) }
    $excluded = @($known | Where-Object { $excludedTargets.ContainsKey($_) })
    $linuxBuild = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot 'build.sh')
    $isRun = {
        param($Row)
        if (Test-ScriptTarget $Row.Target) { return $listed -contains ($Row.Target -replace '/', '\') }
        if ((Test-WorkerTarget $Row.Target) -or (Test-FileTarget $Row.Target)) { return Test-Path -LiteralPath (Join-Path $root $Row.Target) }
        if ($runTargets -contains $Row.Target) { return $true }
        return $Row.Platform -eq 'Linux' -and $linuxBuild -cmatch "(?<![\w-])$([regex]::Escape($Row.Target))(?![\w-])"
    }
    foreach ($record in (Read-IssueRegistry (Join-Path $PSScriptRoot 'issues.json')).Keys) {
        foreach ($row in (Get-RegisteredIssue (Join-Path $PSScriptRoot 'issues.json') $record).Suites) {
            if (-not (& $isRun $row)) { return New-Result 1 @("tools\issues.json, issue #${record}: $($row.Target) is not run by tools\test.ps1") }
        }
    }
    foreach ($record in (Read-ReportRegistry (Join-Path $PSScriptRoot 'bugreports.json')).Keys) {
        foreach ($row in (Get-RegisteredReport (Join-Path $PSScriptRoot 'bugreports.json') $record).Suites) {
            if (-not (& $isRun $row)) { return New-Result 1 @("tools\bugreports.json, ${record}: $($row.Target) is not run by tools\test.ps1") }
        }
    }
    $summary = if ($known.Count) { "$($known.Count - $excluded.Count) CMake test targets, all run" } else { 'test scripts and sources all run' }
    return New-Result 0 (@($summary) + $skipped + ($excluded | ForEach-Object { "excluded $_ : $($excludedTargets[$_])" }))
}

function Test-WorkerDurableObject {
    $problem = Get-NodeProblem
    if ($problem) { return New-Result 1 @($problem) 'missing dependency' }
    return Invoke-Process 'node' @('--no-warnings', (Join-Path $root 'tests\worker_do_migration_tests.mjs'), (Get-WranglerScript)) $root 600 -Live
}

function Test-WorkerWiring {
    $lobby = Join-Path $root 'server\lobby'
    $problems = New-Object System.Collections.Generic.List[string]
    $package = Get-Content -Raw -LiteralPath (Join-Path $lobby 'package.json') | ConvertFrom-Json
    if ($package.scripts.test -notmatch 'test/\*\.test\.js') { $problems.Add('server\lobby\package.json: "test" no longer runs test/*.test.js, so new test files would be skipped') }
    foreach ($name in 'abuse', 'ingress', 'worker', 'relay', 'lobby', 'sessions', 'write_budget', 'metrics', 'public_lobby', 'unx') {
        if (-not (Test-Path -LiteralPath (Join-Path $lobby "test\$name.test.js") -PathType Leaf)) { $problems.Add("server\lobby\test\$name.test.js is missing") }
    }
    $toml = Get-Content -Raw -LiteralPath (Join-Path $lobby 'wrangler.toml')
    $namespace = $null
    if ($toml -notmatch 'name = "WS_UPGRADE_LIMITER"') { $problems.Add('wrangler.toml: the WS_UPGRADE_LIMITER rate limit binding is missing') }
    if ($toml -notmatch 'simple = \{ limit = 30, period = 60 \}') { $problems.Add('wrangler.toml: the upgrade limit is not 30 per 60 seconds') }
    if ($toml -match 'namespace_id = "(\d+)"') { $namespace = $Matches[1] } else { $problems.Add('wrangler.toml: the rate limit has no namespace_id') }
    if ($namespace -in '1001', '2002', '3003') { $problems.Add("wrangler.toml: namespace_id $namespace belongs to another project's lobby") }
    $worker = Get-Content -Raw -LiteralPath (Join-Path $lobby 'src\worker.js')
    if (-not $worker.Contains("new WebSocketRequestResponsePair('ping', 'pong')")) { $problems.Add('worker.js: the ping/pong Hibernation auto-response is missing') }
    if (-not $worker.Contains('handleUpgrade(request, env, stub)')) { $problems.Add('worker.js: upgrades no longer pass the edge limiter') }
    if ($problems.Count) { return New-Result 1 @($problems) }
    return New-Result 0 @("limiter 30 per 60 s, namespace $namespace, ping auto-response, edge gate and 10 protection test files present")
}

# Files that name the markers and paths on purpose: the release checkers and their tests, and docs of what they refuse.
$hygieneNamedBy = 'docs/LINUX.md', 'docs/release.md', 'tests/release_contract_tests.py', 'tools/check-release-folder.ps1',
    'tools/package-linux.sh', 'tools/test-release-check.ps1', 'tools/test.ps1', 'tests/gate_tests.ps1'

function Test-Hygiene {
    $problems = New-Object System.Collections.Generic.List[string]
    $tracked = Get-GitPaths $root @('ls-files')
    if ($tracked.Code -ne 0) { return New-Result 1 @("git ls-files failed ($($tracked.Code)): $($tracked.Error)") }
    $untracked = Get-GitPaths $root @('ls-files', '--others', '--exclude-standard')
    if ($untracked.Code -ne 0) { return New-Result 1 @("git ls-files --others failed ($($untracked.Code)): $($untracked.Error)") }
    $files = @(($tracked.Paths + $untracked.Paths) | Where-Object { $_ } | Sort-Object -Unique)
    if (-not $files.Count) { return New-Result 1 @('git listed no files: is this a git checkout?') }
    $forbidden = '(?i)^(game|user|cache|logs|build|dist|out)/|\.(log|pkg|prx|sprx|self|elf|cpk|psarc|trp|pem|pfx|sav)$|(^|/)(eboot\.bin|\.env|\.dev\.vars|stream\.dat)$|(^|/)(node_modules|\.wrangler)/'
    foreach ($relative in $files) { if ($relative -match $forbidden) { $problems.Add("${relative}: game data, logs, saves, build output, secrets or tool state do not belong in the repository") } }
    $textual = '.c', '.h', '.cpp', '.inc', '.py', '.ps1', '.sh', '.js', '.mjs', '.md', '.txt', '.json', '.cmake', '.toml', '.yml', '.in', '.desktop', '.xml'
    $markers = 'DEBUG_SAULO', 'PRIVATE KEY-----'
    $absolute = '(?i)\b[A-Z]:\\(Users|VisualStudio)\\'
    $secret = 'ghp_[A-Za-z0-9]{30,}|github_pat_[A-Za-z0-9_]{30,}|AKIA[0-9A-Z]{16}|xox[baprs]-[A-Za-z0-9-]{20,}|sk-[A-Za-z0-9]{32,}'
    $checked = 0
    foreach ($relative in $files) {
        if ($textual -notcontains [IO.Path]::GetExtension($relative).ToLowerInvariant()) { continue }
        $path = Join-Path $root $relative
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { continue }
        $checked++
        Step-Progress
        $named = $hygieneNamedBy -contains $relative
        $number = 0
        foreach ($line in [IO.File]::ReadAllLines($path)) {
            $number++
            if (-not $named) {
                foreach ($marker in $markers) { if ($line.Contains($marker)) { $problems.Add("${relative}:${number}: $marker") } }
                if ($line -match $absolute) { $problems.Add("${relative}:${number}: a path of one machine: $($Matches[0])") }
            }
            if ($line -match $secret) { $problems.Add("${relative}:${number}: looks like a credential") }
        }
    }
    if ($problems.Count) { return New-Result 1 @($problems | Select-Object -First 40) }
    return New-Result 0 @("$checked text files and $($files.Count) paths clean")
}

function Get-ReleaseName {
    $cmake = Get-Content -Raw -LiteralPath (Join-Path $root 'CMakeLists.txt')
    if ($cmake -notmatch '(?m)^project\(alienation_pc VERSION ([0-9]+\.[0-9]+\.[0-9]+)') { return $null }
    return "AlienationPC-v$($Matches[1])"
}

function Test-ChecksumFile([string]$Artifact) {
    $file = "$Artifact.sha256"
    if (-not (Test-Path -LiteralPath $Artifact -PathType Leaf)) { return "missing $Artifact" }
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { return "missing $file" }
    $line = Get-Content -LiteralPath $file -TotalCount 1
    if ($line -notmatch '^([0-9a-f]{64})  (.+)$' -or $Matches[2] -ne (Split-Path $Artifact -Leaf)) { return "$file is not '<sha256>  <name>'" }
    $expected = $Matches[1]
    if ((Get-FileHash -LiteralPath $Artifact -Algorithm SHA256).Hash.ToLowerInvariant() -ne $expected) { return "$file does not match" }
    return $null
}

function Test-WindowsRelease {
    $name = Get-ReleaseName
    if (-not $name) { return New-Result 1 @('project VERSION not found in CMakeLists.txt') }
    $dist = Join-Path $root 'dist'
    $folder = Join-Path $dist "$name-windows-x64"
    $zip = "$folder.zip"
    $lines = New-Object System.Collections.Generic.List[string]
    $problem = Test-ChecksumFile $zip
    if ($problem) { return New-Result 1 @($problem, 'run tools\package-release.ps1 (or tools\package.ps1) first') }
    if (-not (Test-Path -LiteralPath $folder -PathType Container)) { return New-Result 1 @("missing $folder") }
    $verify = Invoke-Process $hostShell.Path @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $root 'tools\package.ps1'), '-VerifyOnly', $folder) $root 600
    $verify.Lines | ForEach-Object { $lines.Add($_) }
    if ($verify.Code -ne 0) { return New-Result 1 @($lines) }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [IO.Compression.ZipFile]::OpenRead($zip)
    try { $entries = @($archive.Entries | Where-Object { $_.Name } | ForEach-Object { $_.FullName } | Sort-Object) } finally { $archive.Dispose() }
    $staged = @(Get-ChildItem -LiteralPath $folder -Recurse -File | ForEach-Object { "$name-windows-x64/" + $_.FullName.Substring($folder.Length + 1).Replace('\', '/') } | Sort-Object)
    if (Compare-Object $entries $staged) { return New-Result 1 @($lines + 'the ZIP does not hold exactly the verified folder') }
    if (@($entries | Where-Object { $_ -match '(?i)\.(pdb|debug)$|symbols/' }).Count) { return New-Result 1 @($lines + 'the ZIP holds debug symbols') }
    $lines.Add("$($entries.Count) files in $(Split-Path $zip -Leaf), checksum matches")
    return New-Result 0 @($lines)
}

function Test-LinuxRelease {
    $name = Get-ReleaseName
    if (-not $name) { return New-Result 1 @('project VERSION not found in CMakeLists.txt') }
    $image = Join-Path $root "dist\$name-x86_64.AppImage"
    $problem = Test-ChecksumFile $image
    if ($problem) { return New-Result 1 @($problem, 'run tools\package-release.ps1 first') }
    $bytes = New-Object byte[] 11
    $stream = [IO.File]::OpenRead($image)
    try { [void]$stream.Read($bytes, 0, 11) } finally { $stream.Dispose() }
    if (-not ($bytes[0] -eq 0x7f -and $bytes[1] -eq 0x45 -and $bytes[8] -eq 0x41 -and $bytes[9] -eq 0x49 -and $bytes[10] -eq 2)) {
        return New-Result 1 @("$(Split-Path $image -Leaf) is not a type 2 AppImage")
    }
    return New-Result 0 @("$(Split-Path $image -Leaf): type 2 AppImage, $([math]::Round((Get-Item -LiteralPath $image).Length / 1MB, 1)) MB, checksum matches")
}

function Test-GitWhitespace {
    if (-not (Get-Command git -ErrorAction SilentlyContinue)) { return New-Result 1 @('git was not found: it is needed for git diff --check') }
    $lines = New-Object System.Collections.Generic.List[string]
    $code = 0
    foreach ($arguments in @('diff', '--check'), @('diff', '--cached', '--check')) {
        $result = Get-GitLines $arguments
        if ($result.Code -ne 0) { $code = 1; $lines.Add("git $($arguments -join ' ') reported problems:"); $result.Lines | ForEach-Object { $lines.Add($_) } }
    }
    $untracked = Get-GitPaths $root @('ls-files', '--others', '--exclude-standard')
    if ($untracked.Code -ne 0) { $code = 1; $lines.Add("git ls-files --others failed ($($untracked.Code)): $($untracked.Error)") }
    $textual = '.c', '.h', '.cpp', '.inc', '.py', '.ps1', '.sh', '.js', '.mjs', '.md', '.txt', '.json', '.cmake', '.toml', '.yml'
    $checked = 0
    foreach ($relative in $untracked.Paths) {
        if ($textual -notcontains [IO.Path]::GetExtension($relative).ToLowerInvariant()) { continue }
        $path = Join-Path $root $relative
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { continue }
        $checked++
        Step-Progress
        $number = 0
        foreach ($line in [IO.File]::ReadAllLines($path)) {
            $number++
            if ($line -match '[ \t]$') { $code = 1; $lines.Add("${relative}:${number}: trailing whitespace (new file)") }
            elseif ($line -match '^(<<<<<<<|>>>>>>>) ') { $code = 1; $lines.Add("${relative}:${number}: conflict marker (new file)") }
        }
    }
    if ($code -eq 0) { $lines.Add("clean, plus $checked new text files") }
    return New-Result $code @($lines)
}

function Invoke-TreeSnapshot([string[]]$Arguments) {
    $python = Get-Python
    if (-not $python) { return New-Result 2 @('Python is required for working tree snapshots') }
    return Invoke-Process $python.Exe ($python.Args + @('-I', '-B', (Join-Path $root 'tools\tree_snapshot.py')) + $Arguments) $root 120
}

function Test-TreeUnchanged {
    $result = Invoke-TreeSnapshot @('compare', $script:TreeBefore, $script:TreeCurrent)
    if ($result.Code -ne 0) { return New-Result 1 (@('working tree differs from the start:') + $result.Lines) }
    return New-Result 0 @('git state identical before and after')
}

# --- the dependency-bearing kinds ----------------------------------------------------------------------------------

function Start-DevLobby {
    $node = Get-Command node -ErrorAction SilentlyContinue
    $lobby = [pscustomobject]@{ Process = $null; Port = 0; Dir = (Join-Path $tempDir 'lobby'); Error = $null; Node = $node }
    New-Item -ItemType Directory -Force -Path $lobby.Dir | Out-Null
    $probe = [System.Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $probe.Start(); $lobby.Port = $probe.LocalEndpoint.Port; $probe.Stop()
    $server = Join-Path $root 'server\lobby\local\server.js'
    # A token of this run only, for the lobby's loopback /admin API (the developer's side of Bug Report tests).
    $env:ALN_TEST_ADMIN_TOKEN = [guid]::NewGuid().ToString('N')
    $script:Validation.Protector.Secrets += $env:ALN_TEST_ADMIN_TOKEN
    $lobby.Process = Start-Process -FilePath $node.Source -WindowStyle Hidden -PassThru `
        -RedirectStandardOutput (Join-Path $lobby.Dir 'out.log') -RedirectStandardError (Join-Path $lobby.Dir 'err.log') `
        -ArgumentList @('--no-warnings', "`"$server`"", '--host', '127.0.0.1', '--port', $lobby.Port, '--test-admin')
    $ready = $false
    for ($i = 0; $i -lt 80 -and -not $ready -and -not $lobby.Process.HasExited; $i++) {
        Start-Sleep -Milliseconds 250
        Step-Progress
        try { $ready = "$((Invoke-RestMethod -Uri "http://127.0.0.1:$($lobby.Port)/" -TimeoutSec 2).service)" -like 'alienation-lobby*' } catch { }
    }
    if (-not $ready) { $lobby.Error = "the development lobby did not start: $(Get-Content -Raw -LiteralPath (Join-Path $lobby.Dir 'err.log') -ErrorAction SilentlyContinue)" }
    return $lobby
}

function Stop-DevLobby($Lobby) {
    if ($Lobby.Process -and -not $Lobby.Process.HasExited) { $Lobby.Process.Kill(); $Lobby.Process.WaitForExit(5000) | Out-Null }
}

function Get-NodeProblem([switch]$NeedNpm) {
    $node = Get-Command node -ErrorAction SilentlyContinue
    if (-not $node) { return 'Node.js 22.13 or later was not found. Install it (winget install OpenJS.NodeJS.LTS) and open a new terminal.' }
    if ($NeedNpm -and -not (Get-Command npm -ErrorAction SilentlyContinue)) { return 'npm was not found next to Node.js. Reinstall Node.js (winget install OpenJS.NodeJS.LTS) and open a new terminal.' }
    $version = ((& $node.Source --version) -replace '^v', '').Trim()
    if ([version]$version -lt [version]'22.13.0') { return "Node.js $version is older than 22.13. Update it (winget upgrade OpenJS.NodeJS.LTS)." }
    if (-not (Test-Path -LiteralPath (Join-Path $root 'server\lobby\package.json'))) { return 'server\lobby\package.json is missing.' }
    return $null
}

# Test targets ninja would rebuild; nothing is compiled. A dry run stops at an unfinished manifest check (the
# CONFIGURE_DEPENDS globs make it always dirty) and plans nothing, so the manifest is brought up to date first (a real
# check that only reruns CMake when the globs or CMake files changed) and the plan is read from a copy of it that no
# edge regenerates. StaleKnown stays false when no plan could be made.
function Get-StaleTargets([string[]]$Targets) {
    $script:StaleKnown = $false
    if (-not $script:NinjaReady -or -not $Targets.Count) { return @() }
    $manifest = Invoke-Process 'ninja' @('-C', $buildDir, 'build.ninja') $root 600
    if ($manifest.Code -ne 0) { return @() }
    $planFile = Join-Path $tempDir 'build.plan.ninja'
    try {
        Copy-Item -LiteralPath (Join-Path $buildDir 'build.ninja') -Destination $planFile -Force
        $plan = Invoke-Process 'ninja' (@('-C', $buildDir, '-f', $planFile, '-n', '-k', '0') + $Targets) $root 300
    } finally {
        Remove-Item -LiteralPath $planFile -Force -ErrorAction SilentlyContinue
    }
    if ($plan.Code -ne 0 -or @($plan.Lines | Where-Object { $_ -match 'Re-running CMake' }).Count) { return @() }
    $script:StaleKnown = $true
    return @($plan.Lines | Where-Object { $_ -match '^\[\d+/\d+\]' } | ForEach-Object { [regex]::Matches($_, 'aln-[A-Za-z0-9-]+-tests') } | ForEach-Object { $_.Value } | Sort-Object -Unique)
}

# Trusted: ninja confirmed the selected targets current after building them. Otherwise (-NoBuild, or no toolchain) the plan
# made before the run decides.
function Get-BinaryProblem([string]$Name) {
    $exe = Join-Path $binDir "$Name.exe"
    if (-not $configured) { return "the build folder $buildDir is not configured (no build.ninja): run tools\build.ps1 once, then .\tools\test.ps1 -Build" }
    if ($script:BuildFailed -contains $Name) { return 'the test target did not build, so its old binary was not run' }
    $how = if ($NoBuild) { 'build it with: .\tools\test.ps1 -Build, or run without -NoBuild' } else { 'the toolchain or ninja is missing, so it could not be built: .\tools\test.ps1 -Build' }
    if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { return "no test binary $exe ($how)" }
    if ($script:Trusted) { return $null }
    if (-not $script:StaleKnown) { return "the build folder is out of date (CMake has to run again) or ninja could not plan it, so the binary cannot be trusted ($how)" }
    if ($script:StaleTargets -contains $Name) { return "the binary is older than its sources ($how)" }
    return $null
}

function Invoke-NativeSuite([string]$Exe, [string[]]$Arguments = @(), [int]$TimeoutSec = 900) {
    $directory = Join-Path $tempDir ('suite-' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $directory -ErrorAction Stop | Out-Null
    $env:TEMP = $env:TMP = $env:TMPDIR = $directory
    try { return Invoke-Process $Exe $Arguments $directory $TimeoutSec -Live }
    finally { $env:TEMP = $env:TMP = $env:TMPDIR = $tempDir }
}

function Invoke-SuiteRun($Suite) {
    $extra = @($Suite.Options['Args'] | Where-Object { $_ })
    $limit = if ($Suite.Options['Timeout']) { $Suite.Options['Timeout'] } else { 900 }
    switch ($Suite.Kind) {
        'check' { return & $Suite.Options['Run'] }
        'exe' {
            $exe = Join-Path $binDir "$($Suite.Name).exe"
            $unavailable = Get-BinaryProblem $Suite.Name
            if ($unavailable) { return New-Result 127 @($unavailable) 'test binary' }
            if ($Suite.Options['Packages']) {
                $folder = $Packages
                if (-not $folder -and (Test-Path -LiteralPath (Join-Path $root 'game') -PathType Container) -and
                    @(Get-ChildItem -LiteralPath (Join-Path $root 'game') -Filter '*.pkg' -File -ErrorAction SilentlyContinue).Count) { $folder = Join-Path $root 'game' }
                if ($folder -and -not (Test-Path -LiteralPath $folder -PathType Container)) { return New-Result 1 @("the real package folder does not exist: $folder") }
                $previous = $env:ALN_TEST_PACKAGES
                $env:ALN_TEST_PACKAGES = if ($folder) { (Get-Item -LiteralPath $folder).FullName }
                try { return Invoke-NativeSuite $exe }
                finally { $env:ALN_TEST_PACKAGES = $previous }
            }
            if ($Suite.Options['DlcPackages']) {
                if ($DlcPackages -and -not (Test-Path -LiteralPath $DlcPackages -PathType Container)) { return New-Result 1 @("the real DLC package folder does not exist: $DlcPackages") }
                $previousDlc = $env:ALN_TEST_DLC_PACKAGES
                $env:ALN_TEST_DLC_PACKAGES = if ($DlcPackages) { (Get-Item -LiteralPath $DlcPackages).FullName }
                try { return Invoke-NativeSuite $exe }
                finally { $env:ALN_TEST_DLC_PACKAGES = $previousDlc }
            }
            $arguments = @()
            if ($Suite.Options['Args']) { $arguments = @($Suite.Options['Args']) }
            return Invoke-NativeSuite $exe $arguments
        }
        'linux' { return Invoke-LinuxSuite $Suite.Name $extra $limit $Suite.Options['Lobby'] }
        'linux-node' { return Invoke-LinuxNodeSuite $Suite.Name $limit }
        'linux-python' { return Invoke-LinuxFileSuite 'python' $Suite.Name $extra $limit }
        'linux-shell' { return Invoke-LinuxFileSuite 'shell' $Suite.Name @() $limit }
        'linux-workerd' { return Invoke-LinuxFileSuite 'workerd' $Suite.Name @() $limit }
        'python' {
            $python = Get-VenvPythonOrNull
            if (-not $python) {
                return New-Result 1 @("the project Python environment is missing or incomplete (.venv with $((@($script:PythonPackages.Values)) -join ', ')); run tools\setup.ps1 -InstallPython") 'missing dependency'
            }
            $script = Join-Path $root $Suite.Name
            if (-not (Test-Path -LiteralPath $script -PathType Leaf)) { return New-Result 127 @("missing script: $script") }
            return Invoke-Process $python (@('-I', '-B', $script) + $extra) $root $limit -Live -CodePage $ansiCodePage
        }
        'script' {
            $script = Join-Path $root $Suite.Name
            if (-not (Test-Path -LiteralPath $script -PathType Leaf)) { return New-Result 127 @("missing script: $script") }
            return Invoke-Process $Suite.Options['Host'].Path (@('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script) + $extra) $root $limit -Live
        }
        'node' {
            # Without the test runner's own process around it, the file's counter-proof records reach the log as it writes them.
            if ($Suite.Name -cmatch $script:WorkerTestPattern) {
                $problem = Get-NodeProblem
                if ($problem) { return New-Result 1 @($problem) 'missing dependency' }
                return Invoke-Process 'node' @('--no-warnings', '--test-reporter=spec', "test/$(($Suite.Name -split '/')[-1])") (Join-Path $root 'server\lobby') $limit -Live -CodePage 65001
            }
            $problem = Get-NodeProblem -NeedNpm
            if ($problem) { return New-Result 1 @($problem) 'missing dependency' }
            if ($Suite.Options['Files']) { return Invoke-Process 'node' (@('--test') + $Suite.Options['Files']) (Join-Path $root 'server\lobby') 600 -Live }
            return Invoke-Process 'npm' @('test') (Join-Path $root 'server\lobby') 600 -Live
        }
        'hle' {
            $exe = Join-Path $binDir "$($Suite.Name).exe"
            $unavailable = Get-BinaryProblem $Suite.Name
            if ($unavailable) { return New-Result 127 @($unavailable) 'test binary' }
            $problem = Get-NodeProblem
            if ($problem) { return New-Result 1 @($problem) 'missing dependency' }
            $lobby = Start-DevLobby
            try {
                if ($lobby.Error) { return New-Result 1 @($lobby.Error) }
                $env:ALN_TEST_LOBBY = "ws://127.0.0.1:$($lobby.Port)/"
                $arguments = @()
                if ($Suite.Options['Args']) { $arguments = @($Suite.Options['Args']) }
                return Invoke-NativeSuite $exe $arguments 600
            } finally {
                $env:ALN_TEST_LOBBY = $null
                $env:ALN_TEST_ADMIN_TOKEN = $null
                Stop-DevLobby $lobby
            }
        }
        default { return New-Result 1 @("unknown suite kind $($Suite.Kind)") }
    }
}

# Runs a build whose ninja steps feed the progress area.
function Invoke-NinjaBuild([int]$TargetCount, [scriptblock]$Start) {
    Set-RunStage 'Building' (Format-BuildActivity $TargetCount $null)
    $watch = [System.Diagnostics.Stopwatch]::StartNew()
    $progressHook = $script:WaitHook
    $script:WaitHook = {
        param($OutFile)
        $script:Progress.Activity = Format-BuildActivity $TargetCount (Get-NinjaStatus (Read-TextTail $OutFile))
        & $progressHook $OutFile
    }
    try { $build = & $Start } finally { $script:WaitHook = $progressHook }
    $script:BuildSeconds += $watch.Elapsed.TotalSeconds
    Add-ValidationWarnings $build.Lines
    Set-RunStage 'Preparing' 'test binaries'
    return $build
}

# Incremental build of the test targets only; one failed target does not stop the others, and its suite is then NOT BUILT.
# Returns the failed run of ninja, or nothing.
function Build-TestTargets([string[]]$Targets) {
    if (-not $Targets.Count) { return $null }
    $workerArgs = if ($Jobs -gt 0) { @('-j', [string]$Jobs) } else { @() }
    Write-Validation ('Building {0} test target(s) incrementally: {1}' -f $Targets.Count, ($Targets -join ', '))
    $watch = [System.Diagnostics.Stopwatch]::StartNew()
    $build = Invoke-NinjaBuild $Targets.Count { Invoke-Process 'ninja' (@('-C', $buildDir, '-k', '0') + $workerArgs + $Targets) $root 3600 -Live }
    if ($build.Code -ne 0) { return $build }
    $steps = @($build.Lines | Where-Object { $_ -match '^\[\d+/\d+\]' }).Count
    Write-Validation ('Built {0} target(s), {1} ninja step(s) in {2}' -f $Targets.Count, $steps, (Format-Elapsed $watch.Elapsed.TotalSeconds))
    return $null
}

# Brings the selected C++ test targets up to date before any suite runs (see .DESCRIPTION).
function Update-TestBinaries([string[]]$Targets) {
    if (-not $Targets.Count -or -not $configured) { return }
    if (-not $script:NinjaReady) { return }
    Set-RunStage 'Preparing' 'test binaries'
    if ($NoBuild) { $script:StaleTargets = @(Get-StaleTargets $Targets); return }
    if ($Build) {
        Sync-GpuDependencies *>&1 | ForEach-Object { Write-Validation "$_"; Step-Progress }
        $wanted = $Targets
    } else {
        $stale = @(Get-StaleTargets $Targets)
        $wanted = @(if ($script:StaleKnown) { $stale } else { $Targets })
        if ($script:StaleKnown -and -not $stale.Count) { Write-Validation ('All {0} selected test binaries are current' -f $Targets.Count) }
    }
    $failed = Build-TestTargets $wanted
    if ($wanted.Count) {
        $after = @(Get-StaleTargets $wanted)
        $script:BuildFailed = @(if ($script:StaleKnown) { $after } elseif ($failed) { $wanted })
    }
    if ($failed) {
        $script:BuildProblem = $true
        Add-ValidationProblem 'build of the test targets' "ninja exit code $($failed.Code)" $failed.Lines -InSuites:($script:BuildFailed.Count -gt 0)
    }
    $script:Trusted = $true
}

# ---------------------------------------------------------------------------------------------------------------------
# Run
# ---------------------------------------------------------------------------------------------------------------------
# A target that did not build is one failure of its build, not one more of its suite.
function Test-NotBuilt($Suite) {
    if ($Suite.Kind -eq 'linux') { return $script:LinuxNotBuilt }
    return $script:BuildProblem -and $script:BuildFailed -contains $Suite.Name
}

function Get-SuiteTitle($Suite) {
    if ($Suite.Options['Title']) { return $Suite.Options['Title'] + $Suite.Options['Label'] }
    $name = if ($Suite.Kind -in 'python', 'linux-python', 'script') { (($Suite.Name -split '[\\/]')[-1] -replace '(_tests)?\.(ps1|py)$', '') -replace '_', ' ' } else { $Suite.Name }
    return $name + $Suite.Options['Label']
}

function Get-CommandLine($Bound) {
    $text = '.\tools\test.ps1'
    foreach ($name in $Bound.Keys) {
        $value = $Bound[$name]
        if ($value -is [switch]) { if ($value) { $text += " -$name" }; continue }
        if ($value -is [array]) { $value = $value -join ',' }
        if ($name -in 'Packages', 'DlcPackages') { $value = '<folder>' }
        $text += " -$name " + $(if ("$value" -match '\s') { "'$value'" } else { "$value" })
    }
    return $text
}

function Get-RunFacts([string]$Command, $Terminal) {
    $git = Get-ValidationGitFacts $root
    $release = Get-ReleaseName
    $place = if ($env:CI) { 'CI' } elseif ($env:TERM_PROGRAM -eq 'vscode' -or $Host.Name -eq 'Visual Studio Code Host') { 'VS Code' } elseif ($env:WT_SESSION) { 'Windows Terminal' } else { 'console' }
    return [ordered]@{
        Project = 'Alienation PC'
        Version = $(if ($release) { ($release -split '-v')[-1] } else { '' })
        Branch = $git.Branch
        Commit = $git.Commit
        Changes = $(if ($null -eq $git.Modified) { 'unknown' } elseif ($git.Modified) { 'uncommitted changes' } else { 'none' })
        Command = $Command
        System = [Environment]::OSVersion.VersionString
        PowerShell = '{0} ({1})' -f $PSVersionTable.PSVersion, $PSVersionTable.PSEdition
        'Shells found' = @($shells.All | ForEach-Object { $_.Label }) -join ', '
        Environment = $place
        Terminal = '{0}, {1}; host {2}, redirected {3}, VT {4}, width {5}' -f $Terminal.Mode, $Terminal.Reason, $Terminal.Host, $Terminal.Redirected, $Terminal.VirtualTerminal, $Terminal.Width
        WSL = "$env:WSL_DISTRO_NAME"
    }
}

# A part that needs PowerShell 7 was covered only when the same suite passed there in this run.
function Add-CoreOnlySkips {
    foreach ($skip in $coreOnlySkips) {
        $covered = $false
        for ($i = 0; $i -lt $entries.Count; $i++) {
            $shell = $entries[$i].Interpreter
            if ($shell -and $shell.Edition -eq 'Core' -and $shell.Major -ge 7 -and $suites[$i].Name -eq $skip.Name -and $entries[$i].Status -eq 'PASS') { $covered = $true }
        }
        if (-not $covered) { Add-ValidationSkippedPart $skip.Entry $skip.Line }
    }
    $coreOnlySkips.Clear()
}

function Set-RunStage([string]$Stage, [string]$Activity) {
    if ($script:Progress.Stage -ne $Stage -or -not $script:Validation.Stages.Count) { Set-ValidationStage $Stage }
    Set-ProgressStage $script:Progress $Stage $Activity $clock.Elapsed.TotalSeconds
}

$configured = Test-Path -LiteralPath (Join-Path $buildDir 'build.ninja')
$script:NinjaReady = $false
$script:StaleTargets = @()
$script:StaleKnown = $false
$script:BuildFailed = @()
$script:BuildProblem = $false
$script:Trusted = $false
$script:BuildSeconds = 0.0
$script:TreeStopped = $false
$script:Finished = $false
$aborted = $false
$exitCode = 1
$coreOnlySkips = New-Object System.Collections.Generic.List[object]

$historyPath = if ($env:ALN_TEST_HISTORY) { $env:ALN_TEST_HISTORY } else { Join-Path $root 'build\test-history\timings.json' }
$validationRoot = if ($env:ALN_VALIDATION_ROOT) { $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($env:ALN_VALIDATION_ROOT) } else { Join-Path $root 'build\logs\validation' }
$selection = New-ValidationSelection $Filter $issueNumbers $suites.Count $(if ($registered) { $suites.Count } else { $allSuites.Count }) $reportName
$variant = Get-RunVariant ([bool]$SkipGameData) ([bool]$Packages) ([bool]$DlcPackages)
$runKey = Get-RunKey $Filter $suites.Count ($variant + (Get-ShellVariant @($suites | Where-Object { $_.Kind -eq 'script' } | ForEach-Object { $_.Options['Host'].HistoryLabel }))) $issueNumbers
$script:History = New-TestHistory $historyPath
$previousRun = Get-PreviousRun $script:History $runKey
$terminal = Get-TerminalMode
$number = 0
$entries = @(foreach ($suite in $suites) { $number++; New-ValidationSuite $number $suite.Section ($suite.Name + $suite.Options['Label']) (Get-SuiteTitle $suite) $suite.Options['HistoryName'] $suite.Options['Host'] "$($suite.Options['Platform'])" $suite.Options['Issues'] ([int]$suite.Options['Mutations']) })
$progressSuites = @($entries | ForEach-Object {
        $estimate = Get-DurationEstimate $script:History ($suites[$_.Number - 1].Options['HistoryName'] + $variant)
        New-ProgressSuite $_.Title $estimate.Seconds $estimate.Known $estimate.Previous
    })
$script:Progress = New-ProgressReporter $progressSuites 0 $(if ($showDetail) { 'plain' } else { $terminal.Mode }) (New-ProgressWriter)
$script:WaitHook = { param($OutFile) $null = Update-Progress $script:Progress $clock.Elapsed.TotalSeconds }

# Nothing may open a window or an audio device, nothing may reach a real lobby by environment, and a run started by a suite
# keeps its reports in this run's temporary folder.
$environment = [ordered]@{ TEMP = $tempDir; TMP = $tempDir; TMPDIR = $tempDir;
    SDL_VIDEODRIVER = 'dummy'; SDL_AUDIODRIVER = 'dummy'; PYTHONDONTWRITEBYTECODE = '1'; ALN_LOBBY = $null; ALN_ONLINE = $null; ALN_ONLINE_NAME = $null;
    ALN_UPNP = $null; ALN_UDP_PORT = $null; ALN_STUN = $null; ALN_TEST_LOBBY = $null; ALN_TEST_ADMIN_TOKEN = $null; ALN_VALIDATION_ROOT = (Join-Path $tempDir 'validation');
    NPM_CONFIG_UPDATE_NOTIFIER = 'false'; NPM_CONFIG_FUND = 'false'; NPM_CONFIG_AUDIT = 'false'; GIT_OPTIONAL_LOCKS = '0'; WSL_UTF8 = '1' }
$savedEnvironment = @{}
foreach ($name in $environment.Keys) { $savedEnvironment[$name] = [Environment]::GetEnvironmentVariable($name) }
$diagnostics = $null

try {
    Start-Validation $root $validationRoot (Get-RunFacts (Get-CommandLine $PSBoundParameters) $terminal) $selection $entries $showDetail $clock
    if (-not $selection.Partial) { foreach ($entry in $notRunSuites) { $script:Validation.NotRun.Add($entry) } }
    if ($script:History.Problem) { Write-Validation "Timing history: the file was $($script:History.Problem), so this run started without it" }
    $diagnostics = New-TestTempDirectory 'aln-tree-snapshots' $root
    foreach ($name in $environment.Keys) { [Environment]::SetEnvironmentVariable($name, $environment[$name]) }
    Set-RunStage 'Preparing' 'toolchain'
    if ($Build -and -not $configured) { Stop-Tool "Run tools\build.ps1 first: it configures the build ($buildDir has no build.ninja)." }
    if ($configured) {
        $tc = $script:Toolchains.Keys | ForEach-Object { Get-ToolchainStatus $_ } | Where-Object { $_.Ready } | Select-Object -First 1
        if ($tc) { $env:PATH = "$($tc.Bin);$env:PATH"; $script:NinjaReady = [bool](Get-Command ninja -ErrorAction SilentlyContinue) }
    }

    Set-RunStage 'Preparing' 'working tree snapshot'
    $script:TreeBefore = Join-Path $diagnostics.Path '000-before.json'
    $script:TreeCurrent = $script:TreeBefore
    $residue = Invoke-TreeSnapshot @('check', $root)
    if ($residue.Code -ne 0) {
        $script:TreeStopped = $true
        throw ("Unexpected repository residue was found and was NOT deleted:`n" + ($residue.Lines -join "`n"))
    }
    $snapshot = Invoke-TreeSnapshot @('snapshot', $root, $script:TreeBefore)
    if ($snapshot.Code -ne 0) { $script:TreeStopped = $true; throw "Cannot capture initial working tree: $($snapshot.Lines -join ' ')" }
    Write-Validation $snapshot.Lines

    if ($registered -and $gameBuilds.Count) {
        $data = Test-GameData
        Write-Validation $data.Lines
        if ($data.Code -ne 0) {
            $needed = @($registered.Issues | Where-Object { @(Get-MissingGameFiles $_.GameBuilds).Count } | ForEach-Object { $_.Number })
            Add-ValidationProblem 'prepared game builds' (@($data.Lines | ForEach-Object { $_.Trim() }) -join ' ') -Issues $needed
        }
    }
    if (@($suites | Where-Object { $_.Kind -eq 'linux-python' }).Count) { Update-LinuxPython }
    $linuxNodeSuites = @($suites | Where-Object { $_.Kind -in 'linux-node', 'linux-workerd' -or ($_.Kind -eq 'linux' -and $_.Options['Lobby']) })
    if ($linuxNodeSuites.Count) { Update-LinuxNode }
    $cppSuites = @($suites | Where-Object { $_.Kind -in 'exe', 'hle' } | ForEach-Object { $_.Name } | Sort-Object -Unique)
    Update-TestBinaries $cppSuites
    Update-LinuxBinaries @($suites | Where-Object { $_.Kind -eq 'linux' -and -not ($script:LinuxNodeProblem -and $linuxNodeSuites -contains $_) } | ForEach-Object { $_.Name } | Sort-Object -Unique)
    Set-RunStage 'Preparing' 'working tree snapshot'
    $afterBuild = Join-Path $diagnostics.Path '001-after-build.json'
    $snapshot = Invoke-TreeSnapshot @('snapshot', $root, $afterBuild)
    if ($snapshot.Code -ne 0) { $script:TreeStopped = $true; throw "Cannot capture working tree after test build: $($snapshot.Lines -join ' ')" }
    Write-Validation $snapshot.Lines
    $comparison = Invoke-TreeSnapshot @('compare', $script:TreeCurrent, $afterBuild)
    if ($comparison.Code -ne 0) { $script:TreeStopped = $true; throw "Test build changed the working tree: $($comparison.Lines -join '; ')" }
    $script:TreeCurrent = $afterBuild

    Set-RunStage 'Running' ''
    for ($index = 0; $index -lt $entries.Count; $index++) {
        $suite = $suites[$index]
        $entry = $entries[$index]
        $label = $entry.Name
        Start-ProgressSuite $script:Progress $index $clock.Elapsed.TotalSeconds
        Start-ValidationSuite $entry
        if ($showDetail) { Write-Host "==> $label" -ForegroundColor Cyan }
        $watch = [System.Diagnostics.Stopwatch]::StartNew()
        try { $run = Invoke-SuiteRun $suite }
        catch { $run = New-Result 1 @("the suite could not run: $($_.Exception.Message)") }
        $watch.Stop()
        $ended = $clock.Elapsed.TotalSeconds
        if (-not $run.Live) { Write-Validation $run.Lines }

        $afterSuite = Join-Path $diagnostics.Path ('{0:D3}-after-suite.json' -f ($index + 2))
        $treeProblem = @()
        $snapshot = Invoke-TreeSnapshot @('snapshot', $root, $afterSuite, $script:TreeCurrent, $label)
        if ($snapshot.Code -notin 0, 1) {
            $treeProblem = @("working tree snapshot failed after ${label}:") + $snapshot.Lines
        } else {
            Write-Validation @($snapshot.Lines | Where-Object { $_ -match '^git warning: ' })
            if ($snapshot.Code -ne 0) { $treeProblem = @($snapshot.Lines | Where-Object { $_ -and $_ -notmatch '^git warning: ' }) }
            if ($snapshot.Code -ne 0 -and -not $treeProblem.Count) { $treeProblem = @("working tree comparison failed after ${label}") }
            $script:TreeCurrent = $afterSuite
        }
        if ($treeProblem.Count) {
            $script:TreeStopped = $true
            Write-Validation $treeProblem
            $run = New-Result 1 $treeProblem 'working tree'
        }

        $lines = @($run.Lines)
        $status = if ($run.Code -eq 0) { 'PASS' } else { 'FAIL' }
        $problem = ''
        $cause = $run.Cause
        $reported = Get-ValidationChecks $lines
        $checks = [Math]::Max($reported, 0)
        if ($run.TimedOut) { $status = 'TIMEOUT'; $problem = $lines[-1] -replace '^TIMEOUT: ', 'no result, ' }
        elseif ($treeProblem.Count) { $problem = $treeProblem -join ' ' }
        elseif ($cause -eq 'test binary' -and (Test-NotBuilt $suite)) { $status = 'NOT BUILT' }
        elseif ($cause -eq 'Linux unavailable') { $status = 'NOT RUN'; $problem = $lines[0] }
        if ($status -eq 'PASS' -and @($lines | Where-Object { $_ -match '^\s*(FAIL|FAILED)\b' }).Count) { $status = 'FAIL'; Write-Validation 'exit code 0, but the output reports FAIL' }
        $short = if ($status -eq 'PASS') { Get-ValidationCheckProblem $suite.Kind $reported ([int]$suite.Options['MinChecks']) $lines }
        if ($short) { $status = $short.Status; $problem = $short.Text }
        $unread = @(Get-ValidationUnreadBuilds $lines $suite.Options['Builds'])
        if ($status -eq 'PASS' -and $unread.Count) { $status = 'FAIL'; $problem = "game build(s) never read: $($unread -join ', ')" }
        $entry.Mutations = @(Get-ValidationMutations $lines)
        $missed = @($entry.Mutations | Where-Object { -not $_.Detected })
        $torn = @(Get-ValidationTornMutations $lines)
        if ($torn.Count) { Write-Validation "$($torn.Count) counter-proof record(s) torn by another message" }
        if ($status -eq 'PASS' -and $missed.Count) { $status = 'FAIL'; $problem = "counter-proof $($missed[0].Id): $($missed[0].Outcome), $($missed[0].Property)" }
        elseif ($status -eq 'PASS' -and $torn.Count) { $status = 'FAIL'; $problem = "$($torn.Count) counter-proof record(s) torn: $($torn[0])" }
        elseif ($status -eq 'PASS' -and $entry.Mutations.Count -lt $entry.Expected) { $status = 'FAIL'; $problem = "only $($entry.Mutations.Count) of $($entry.Expected) counter-proofs ran" }
        $summary = ''
        if ($suite.Kind -in 'node', 'linux-node') {
            $count = @{}
            foreach ($line in $lines) { if ($line -match '^\D*\b(tests|pass|fail|cancelled)\s+(\d+)\s*$') { $count[$Matches[1]] = [int]$Matches[2] } }
            if ($count.ContainsKey('pass')) { $summary = "$($count['tests']) tests, $($count['pass']) pass"; $checks = $count['pass'] }
            if ($status -eq 'PASS' -and (-not $count.ContainsKey('tests') -or $count['tests'] -eq 0 -or $count['fail'] -ne 0 -or $count['cancelled'] -ne 0 -or $count['pass'] -ne $count['tests'])) {
                $status = 'FAIL'
                $problem = 'exit code 0, but the test report shows no tests, or tests that failed, were cancelled or were skipped'
            } elseif ($status -eq 'PASS' -and $count['tests'] -lt $suite.Options['MinTests']) {
                $status = 'FAIL'
                $problem = "only $($count['tests']) tests ran; this suite has at least $($suite.Options['MinTests']) (coverage shrank)"
            }
        } else {
            $last = @($lines | Where-Object { $_ -match '(\d+ checks?|\bOK\b|\bpassed\b|0 failures|0 failed)' })
            if ($last.Count) { $summary = $last[-1].Trim() }
            else {
                $text = @($lines | Where-Object { $_.Trim() })
                if ($text.Count) { $summary = if ($suite.Kind -eq 'check') { $text[0].Trim() } else { $text[-1].Trim() } }
            }
        }
        if ($summary.Length -gt 90) { $summary = $summary.Substring(0, 87) + '...' }
        foreach ($line in $lines) {
            if ($line -notmatch '^\s*skipped\b') { continue }
            if ($line -match 'PowerShell 7 required') { $coreOnlySkips.Add([pscustomobject]@{ Entry = $entry; Name = $suite.Name; Line = $line }) } else { Add-ValidationSkippedPart $entry $line }
        }

        $entry.Checks = $checks
        $entry.Summary = $summary
        Complete-ValidationSuite $entry $status $watch.Elapsed.TotalSeconds $run.Code $lines $problem $cause
        $checkCount = if ($checks -gt 0) { $checks } else { $null }
        Complete-ProgressSuite $script:Progress $status $ended $checkCount
        $script:Progress.Between += $clock.Elapsed.TotalSeconds - $ended
        $null = Add-SuiteSample $script:History ($suite.Options['HistoryName'] + $variant) $status $watch.Elapsed.TotalSeconds $checkCount
        if ($showDetail) {
            $text = '  {0}  {1,-46} {2,6:N1} s  {3}' -f $status, $label, $watch.Elapsed.TotalSeconds, $(if ($status -eq 'PASS') { $entry.Summary } else { $entry.Reason })
            Write-Host $text -ForegroundColor $(if ($status -eq 'PASS') { 'Green' } else { 'Red' })
        }
        if ($script:TreeStopped) { break }
    }
    if ($script:TreeStopped) { foreach ($entry in $entries) { if ($entry.Status -eq 'NOT RUN') { $entry.Reason = 'the run stopped because the working tree changed' } } }
    $script:Finished = $true
    Set-RunStage 'Reporting' 'summary and logs'
} catch {
    $aborted = $true
    $stage = @{ Preparing = 'preparation'; Building = 'build of the test targets' }[$script:Progress.Stage]
    Add-ValidationProblem $(if ($stage) { $stage } else { 'test run' }) $_.Exception.Message
    Write-ValidationText $_.ScriptStackTrace $false
} finally {
    $script:WaitHook = $null
    Stop-LiveProcess
    if (-not $script:TreeStopped) {
        $complete = $script:Finished -and -not @($entries | Where-Object { $_.Status -ne 'PASS' }).Count
        if ($null -ne $script:Progress.SuitesStart) { $null = Add-RunSample $script:History $runKey $complete ($clock.Elapsed.TotalSeconds - $script:Progress.SuitesStart) $suites.Count }
        $null = Save-TestHistory $script:History
    }
    foreach ($name in $environment.Keys) { [Environment]::SetEnvironmentVariable($name, $savedEnvironment[$name]) }
    foreach ($folder in @($(if (-not $script:TreeStopped) { $fixture }), $diagnostics) | Where-Object { $_ }) {
        $left = Remove-RunFolder $folder
        if ($left) { Add-ValidationProblem 'cleanup' $left }
    }

    $timing = Format-TimingReport $script:Progress $clock.Elapsed.TotalSeconds $previousRun
    $buildText = if ($script:BuildSeconds -gt 0) { Format-Elapsed $script:BuildSeconds } elseif ($NoBuild) { 'nothing built (-NoBuild)' } elseif ($script:Trusted) { 'nothing to build, every selected binary was current' } else { 'nothing built' }
    $timing += 'Building test targets: {0}; whole run: {1}' -f $buildText, (Format-Elapsed $clock.Elapsed.TotalSeconds)
    if ($script:History.SaveProblem) { $timing += "Timing history: not saved ($($script:History.SaveProblem))" }
    $interrupted = -not $script:Finished -and -not $aborted
    Add-CoreOnlySkips
    $exitCode = Complete-Validation -Interrupted:$interrupted -Timing $timing
    $latestProblem = ''
    if ($script:Validation.Directory) {
        try { Publish-ValidationLatest $validationRoot $script:Validation.Directory } catch { $latestProblem = $_.Exception.Message }
    }
    Clear-Progress $script:Progress
    if ($showDetail) { Get-ValidationReport -Full | ForEach-Object { Write-Host $_ }; Write-Host '' }
    $width = if ($terminal.Mode -eq 'plain') { 0 } else { Get-ConsoleWidth }
    foreach ($line in Get-ValidationFinalLines $width $latestProblem) {
        if ($line.Color) { Write-Host $line.Text -ForegroundColor $line.Color } else { Write-Host $line.Text }
    }
    # Ctrl+C never reaches the exit below: a process started only for this script would end with 0.
    if ($interrupted) {
        $global:LASTEXITCODE = $exitCode
        $words = [Environment]::GetCommandLineArgs()
        if ($Host.Name -eq 'ConsoleHost' -and ($words -match '(^|[\\/])test\.ps1$') -and -not ($words -match '^[-/]noe')) { $Host.SetShouldExit($exitCode) }
    }
}
exit $exitCode
