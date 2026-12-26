# tools\_progress.ps1 and tools\_test_history.ps1 on simulated time: no sleeps, no console, history files in a temporary
# folder owned by this test.
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'tools\_progress.ps1')
. (Join-Path $root 'tools\_test_history.ps1')

$script:checks = 0
$script:failures = 0
function Check([bool]$Passed, [string]$Name) {
    $script:checks++
    if (-not $Passed) {
        $script:failures++
        Write-Host "FAIL: $Name" -ForegroundColor Red
    }
}

$script:writes = New-Object System.Collections.Generic.List[object]
$capture = { param([string]$Text, [bool]$NoNewline) $script:writes.Add([pscustomobject]@{ Text = $Text; NoNewline = $NoNewline }) }

function New-Run([object[]]$Estimates, [string]$Mode = 'plain', [int]$Width = 0) {
    $suites = @()
    for ($i = 0; $i -lt $Estimates.Count; $i++) {
        $known = $null -ne $Estimates[$i]
        $suites += New-ProgressSuite ("suite-$i") $Estimates[$i] $known $(if ($known) { $Estimates[$i] } else { $null })
    }
    $script:writes.Clear()
    $run = New-ProgressReporter $suites 0 $Mode $capture
    $run.Width = $Width
    return $run
}

# --- durations
Check ((Format-Elapsed 0) -eq '0s' -and (Format-Elapsed 59.9) -eq '59s' -and (Format-Elapsed 61) -eq '1m 01s' -and (Format-Elapsed 3725) -eq '1h 02m 05s') 'elapsed time format'
Check ((Format-Elapsed -5) -eq '0s' -and (Format-Elapsed ([double]::NaN)) -eq '0s' -and (Format-Elapsed 1e9) -eq '99h 00m 00s') 'negative, NaN and absurd durations are clamped'
Check ((Format-Clock 42.9) -eq '00:42' -and (Format-Clock 700) -eq '11:40' -and (Format-Clock 3725) -eq '1:02:05' -and (Format-Clock -1) -eq '00:00') 'clock format'
Check ((Format-Eta $null) -eq '--:--' -and (Format-Eta ([pscustomobject]@{ Seconds = [double]::PositiveInfinity; Confident = $true })) -eq '--:--' -and
       (Format-Eta ([pscustomobject]@{ Seconds = 15; Confident = $true })) -eq '00:15' -and (Format-Eta ([pscustomobject]@{ Seconds = 90; Confident = $false })) -eq '~01:30') 'ETA format: unknown, sure and unsure'

# --- ETA without history: none is shown until suites of this run are known
$run = New-Run @($null, $null, $null, $null)
Start-ProgressSuite $run 0 0
Check ((Format-Eta (Get-ProgressEta $run 1)) -eq '--:--' -and (Format-Eta (Get-ProgressEta $run 500)) -eq '--:--') 'no history, no invented ETA'

# --- ETA with history: only the selected suites, counted down while one runs, never negative
$run = New-Run @(10, 20, 30, 40)
Start-ProgressSuite $run 0 0
$eta = Get-ProgressEta $run 4
Check ([Math]::Abs($eta.Seconds - 96) -lt 0.001 -and $eta.Confident) 'remaining time from history: 6 + 20 + 30 + 40'
Check ((Get-ProgressEta $run 8).Seconds -lt $eta.Seconds) 'the ETA goes down while a suite runs'
$eta = Get-ProgressEta $run 50
Check ([Math]::Abs($eta.Seconds - (0.15 * 50 + 90)) -lt 0.001) 'an overrunning suite expects 15% of its time again'
Set-ProgressStage $run 'Building' '3 test targets' 50
Check ((Format-Eta (Get-ProgressEta $run 50)) -eq '--:--') 'the history of suites says nothing about a build'

$run = New-Run @(10, 10, 10)
Start-ProgressSuite $run 0 0
Complete-ProgressSuite $run 'PASS' 10
$run.Between = 2.0
Check ([Math]::Abs((Get-ProgressEta $run 12).Seconds - 24) -lt 0.001) 'the time between suites is part of the ETA'
foreach ($i in 1, 2) { Start-ProgressSuite $run $i 12; Complete-ProgressSuite $run 'PASS' 20 }
Check ((Get-ProgressEta $run 20).Seconds -eq 0) 'nothing remains after the last suite'

# --- counts and percent as suites finish
$run = New-Run @(10, 20, 30, 40)
Start-ProgressSuite $run 0 0
Complete-ProgressSuite $run 'PASS' 9 360
Start-ProgressSuite $run 1 9
Complete-ProgressSuite $run 'TIMEOUT' 10 $null
Start-ProgressSuite $run 2 10
$block = Get-ProgressBlock $run 12 100
Check ($block.Count -eq 4 -and $block[0] -eq '[===============---------------] 50% |') "bar, percent and activity: $($block[0])"
Check ($block[1] -eq 'Running    suite-2 (00:02)' -and $block[2] -eq 'Completed  2/4 | PASS 1 | FAIL 1' -and $block[3] -eq 'Elapsed    00:12 | ETA 01:08') "stage, suite, counts and time: $($block -join ' / ')"
Check ($run.Checks -eq 360 -and (Get-FinishedSuites $run).Count -eq 2 -and (Get-RunningSuite $run).Name -eq 'suite-2') 'checks, finished and running suites'
$full = New-Run @(1, 1)
foreach ($i in 0, 1) { Start-ProgressSuite $full $i $i; Complete-ProgressSuite $full 'PASS' ($i + 1) }
Set-ProgressStage $full 'Reporting' 'summary and logs' 2
Check ((Get-RunPercent $full) -eq 99 -and (Get-ProgressBlock $full 2 100)[1] -eq 'Reporting  summary and logs') 'no 100% before the run has a result'
Check ((Get-RunPercent (New-Run @())) -eq 0) 'no suites, no division'

# --- every width: nothing is wider than the terminal, the essentials stay, extras drop out first
$run.Suites[2].Name = 'aln-a-very-long-suite-name-that-cannot-fit-in-a-narrow-terminal-tests (PowerShell 7)'
foreach ($width in 10, 16, 24, 40, 60, 80, 200) {
    $block = @(Get-ProgressBlock $run 12 $width)
    $line = Format-ProgressLine $run 12 $width
    Check (@(@($block) + $line | Where-Object { $_.Length -gt $width }).Count -eq 0 -and $block.Count -eq 4) "everything fits $width columns"
    Check ($block[0].Contains('50%') -and $block[2].Contains('2/4') -and $block[3].Contains('00:12')) "percent, count and time at $width columns: $($block -join ' / ')"
    if ($width -ge 40) { Check ($line.StartsWith('50% | 2/4') -and $line.Contains('00:12 | ETA 01:08')) "the single line keeps them too: $line" }
}
Check (-not (Get-ProgressBlock $run 12 12)[0].Contains('[') -and (Get-ProgressBlock $run 12 24)[0].Contains('[')) 'the bar gives way in a very narrow terminal'
Check ((Get-ProgressBlock $run 12 40)[1].EndsWith('...')) 'a long suite name is shortened'

# --- an unknown suite is estimated from what passed, never from a failure that ended at once
$run = New-Run @($null, $null, $null)
Start-ProgressSuite $run 0 0
Complete-ProgressSuite $run 'FAIL' 0.1
Check ((Get-SuiteEstimate $run $run.Suites[2]) -eq $script:ProgressUnknown) 'a quick failure is not an estimate'
Start-ProgressSuite $run 1 1
Complete-ProgressSuite $run 'PASS' 9
Check ((Get-SuiteEstimate $run $run.Suites[2]) -eq 8) 'an unknown suite takes a passed suite''s time'

# --- a terminal that moves the cursor: one area, redrawn in place, then removed
$escape = [string][char]27
$run = New-Run @(10, 10) 'block' 60
Start-ProgressSuite $run 0 0
$first = $script:writes[0]
Check ($first.NoNewline -and -not $first.Text.Contains("$escape[4A") -and $first.Text.EndsWith("$escape[0J") -and ([regex]::Matches($first.Text, "`n")).Count -eq 4) 'the first drawing takes four lines'
Check (-not (Update-Progress $run 0.2) -and (Update-Progress $run 0.6)) 'redraws are throttled to two a second'
$second = $script:writes[1]
Check ($second.Text.StartsWith("`r$escape[4A") -and $second.Text -match '0% /' -and $first.Text -match '0% \|') 'the next one goes over it, and the activity indicator turns'
Check (([regex]::Matches($second.Text, '\x1b\[\d+m')).Count % 2 -eq 0 -and $second.Text -match '\x1b\[0m\r\n\x1b\[0J$') 'every line ends with the colours reset'
$run.Width = 20
Check ((Get-DrawnRows $run 20) -gt 4) 'a window made narrower is cleared with the rows its old lines take now'
Clear-Progress $run
Check ($script:writes[2].Text -match '^\r\x1b\[\d+A\x1b\[0J$') 'the area is removed before other output'
Clear-Progress $run
Check ($script:writes.Count -eq 3) 'a removed area is not removed again'

# --- a terminal without cursor movement: one line of its width
$run = New-Run @(10, 10) 'line' 50
Start-ProgressSuite $run 0 0
Check ($script:writes[0].NoNewline -and $script:writes[0].Text.StartsWith("`r") -and $script:writes[0].Text.Length -eq 51 -and $script:writes[0].Text -notmatch '\x1b') 'one redrawn line without escape codes'
Clear-Progress $run
Check ($script:writes[1].Text.Trim() -eq '' -and -not $run.Drawn.Count) 'the line is cleared before other output'

# --- redirected output: plain lines, seldom
$run = New-Run @(100, 100)
Start-ProgressSuite $run 0 0
Set-ProgressStage $run 'Running' '' 1
Check ($script:writes.Count -eq 0) 'nothing at the start of a suite or a stage'
Check (-not (Update-Progress $run 29) -and (Update-Progress $run 30)) 'a line every 30 s'
$plain = $script:writes[0]
Check (-not $plain.NoNewline -and $plain.Text -eq '0% | 0/2 | Running suite-0 (00:30) | PASS 0 | FAIL 0 | 00:30 | ETA 02:50') "a plain line: $($plain.Text)"

# --- which terminals are redrawn: animate, host, redirected, cursor movement, width, height, CI
foreach ($case in @(
        @('', 'ConsoleHost', $false, $true, 120, 30, $false, 'block', 'Windows Terminal, VS Code terminal and console'),
        @('', 'ConsoleHost', $false, $false, 120, 30, $false, 'line', 'a console without escape codes'),
        @('', 'ConsoleHost', $false, $true, 120, 4, $false, 'line', 'a window lower than the area'),
        @('', 'ConsoleHost', $true, $true, 120, 30, $false, 'plain', 'redirected output'),
        @('', 'Visual Studio Code Host', $false, $true, 120, 30, $false, 'block', 'VS Code PowerShell extension'),
        @('', 'Visual Studio Code Host', $true, $false, 0, 0, $false, 'plain', 'an editor host without a terminal'),
        @('', 'Windows PowerShell ISE Host', $false, $false, 120, 0, $false, 'plain', 'PowerShell ISE'),
        @('', 'ServerRemoteHost', $false, $true, 120, 30, $false, 'plain', 'a remote session'),
        @('', 'ConsoleHost', $false, $true, 120, 30, $true, 'plain', 'CI'),
        @('0', 'ConsoleHost', $false, $true, 120, 30, $false, 'plain', 'ALN_TEST_ANIMATE=0'),
        @('1', 'ConsoleHost', $true, $true, 0, 0, $true, 'block', 'ALN_TEST_ANIMATE=1'))) {
    $got = Select-TerminalMode $case[0] $case[1] $case[2] $case[3] $case[4] $case[5] $case[6]
    Check ($got.Mode -eq $case[7] -and $got.Reason) "$($case[8]): $($got.Mode), $($got.Reason)"
}
$saved = $env:ALN_TEST_ANIMATE
try {
    $env:ALN_TEST_ANIMATE = '1'; $on = Get-TerminalMode
    $env:ALN_TEST_ANIMATE = '0'; $off = Get-TerminalMode
    Check ($on.Mode -ne 'plain' -and $off.Mode -eq 'plain') 'ALN_TEST_ANIMATE forces the mode of this terminal'
} finally { $env:ALN_TEST_ANIMATE = $saved }

# --- the build: ninja's own counts only
$status = Get-NinjaStatus @('ninja: Entering directory', '[3/49] Building C object a.obj', '[12/49] Linking CXX executable bin\aln-rtc-tests.exe', 'warning: something')
Check ($status.Done -eq 12 -and $status.Total -eq 49 -and $status.Text -like 'Linking*') 'the last ninja step is read'
Check ($null -eq (Get-NinjaStatus @('ninja: no work to do.'))) 'no step, no status'
Check ((Format-BuildActivity 22 $status) -eq '12/49 (24%) aln-rtc-tests.exe') "build activity: $(Format-BuildActivity 22 $status)"
Check ((Format-BuildActivity 1 $null) -eq '1 test target' -and (Format-BuildActivity 22 $null) -eq '22 test targets') 'no percentage before ninja reports a step'
$run = New-Run @(10, 10) 'block' 60
Set-ProgressStage $run 'Building' (Format-BuildActivity 22 $status) 5
Check ((Get-ProgressBlock $run 5 60)[1] -eq 'Building   12/49 (24%) aln-rtc-tests.exe' -and (Get-RunPercent $run) -eq 24) 'the bar follows ninja while building'
Set-ProgressStage $run 'Building' (Format-BuildActivity 22 $null) 6
Check ((Get-RunPercent $run) -eq 0) 'no percentage before the first ninja step'
Set-ProgressStage $run 'Preparing' 'test binaries' 7
Check ((Get-RunPercent $run) -eq 0) 'the build does not count as finished suites'

. (Join-Path $PSScriptRoot 'support\test_temp_dir.ps1')
$fixture = New-TestTempDirectory 'aln-progress-tests' $root
$work = $fixture.Path
try {
    # --- a log another process still writes
    $log = Join-Path $work 'ninja.txt'
    $stream = New-Object System.IO.FileStream($log, [IO.FileMode]::Create, [IO.FileAccess]::Write, [IO.FileShare]::ReadWrite)
    $writer = New-Object System.IO.StreamWriter($stream)
    try {
        foreach ($i in 1..300) { $writer.WriteLine("[$i/300] Building object $i") }
        $writer.Flush()
        $tail = Read-TextTail $log 256
        $status = Get-NinjaStatus $tail
        Check ($status.Done -eq 300 -and $tail[0] -match '^\[\d+/300\]') 'the tail of an open file, from a whole line'
    } finally { $writer.Dispose() }
    Check ((Read-TextTail (Join-Path $work 'none.txt')).Count -eq 0) 'a missing file has no tail'

    # --- history: missing, invalid, newer, failures, limits, comparable runs
    $path = Join-Path $work 'history\timings.json'
    $history = New-TestHistory $path
    Check ($history.Problem -eq '' -and $history.Writable -and $history.Suites.Count -eq 0) 'no history file is no history, without a problem'
    $estimate = Get-DurationEstimate $history 'aln-a-tests'
    Check ($null -eq $estimate.Seconds -and -not $estimate.Known) 'no history, no estimate'

    Check (-not (Add-SuiteSample $history 'aln-a-tests' 'FAIL' 0.2)) 'a failed suite is not timed'
    Check (-not (Add-SuiteSample $history 'aln-a-tests' 'PASS' 0)) 'a zero duration is not timed'
    foreach ($seconds in 10, 30, 20) { $null = Add-SuiteSample $history 'aln-a-tests' 'PASS' $seconds 360 }
    $null = Add-SuiteSample $history 'aln-b-tests' 'PASS' 4
    Check (-not (Add-RunSample $history (Get-RunKey '' 2) $false 100 2)) 'an incomplete run is not compared later'
    Check ((Add-RunSample $history (Get-RunKey '' 2) $true 100 2)) 'a complete run is kept'
    Check ((Save-TestHistory $history) -and (Test-Path -LiteralPath $path)) 'the history is written, with its folder'
    $again = New-TestHistory $path
    $estimate = Get-DurationEstimate $again 'aln-a-tests'
    Check ($estimate.Known -and $estimate.Seconds -eq 20 -and $estimate.Previous -eq 20) 'estimate is the median, previous the last run'
    Check ((Get-PreviousRun $again (Get-RunKey '' 2)).seconds -eq 100) 'the previous comparable run'
    Check ($null -eq (Get-PreviousRun $again (Get-RunKey 'aln-a' 2)) -and $null -eq (Get-PreviousRun $again (Get-RunKey '' 3))) 'a filtered run or another selection is not comparable'
    Check ([long]$again.Suites['aln-a-tests'][0].checks -eq 360) 'checks are kept with the duration'

    $variants = @((Get-RunKey '' 2), (Get-RunKey '' 2 (Get-RunVariant $true $false $false)), (Get-RunKey '' 2 (Get-RunVariant $false $true $false)), (Get-RunKey '' 2 (Get-RunVariant $false $false $true)))
    Check (@($variants | Select-Object -Unique).Count -eq 4 -and (Get-RunKey '' 2 (Get-RunVariant $false $false $false)) -eq $variants[0]) 'runs with other inputs have their own history, and the usual one keeps its key'

    Check ((Get-ShellVariant @()) -eq '' -and (Get-ShellVariant @(' (PowerShell 7)', ' (Windows PowerShell 5.1)', ' (PowerShell 7)')) -eq ' [PowerShell 7 x2, Windows PowerShell 5.1 x1]') 'a run by other interpreters is not comparable'

    $first = New-TestHistory $path
    $second = New-TestHistory $path
    $null = Add-SuiteSample $first 'aln-c-tests' 'PASS' 1
    $null = Add-SuiteSample $second 'aln-d-tests' 'PASS' 2
    $null = Save-TestHistory $first
    $null = Save-TestHistory $second
    $merged = New-TestHistory $path
    Check ($merged.Suites.ContainsKey('aln-c-tests') -and $merged.Suites.ContainsKey('aln-d-tests') -and $merged.Suites.ContainsKey('aln-a-tests')) 'two runs never erase each other'

    foreach ($i in 1..12) { $null = Add-SuiteSample $merged 'aln-b-tests' 'PASS' (100 + $i) }
    $null = Save-TestHistory $merged
    $limited = New-TestHistory $path
    Check ($limited.Suites['aln-b-tests'].Count -eq $script:HistorySampleLimit -and (Get-DurationEstimate $limited 'aln-b-tests').Seconds -eq 108.5) 'only the last eight durations count'

    Set-Content -LiteralPath $path -Value '{ not json' -Encoding ascii
    $broken = New-TestHistory $path
    Check ($broken.Problem -eq 'not readable as JSON' -and $broken.Suites.Count -eq 0 -and -not (Get-DurationEstimate $broken 'aln-a-tests').Known) 'an invalid file is no history, with the reason'
    $null = Add-SuiteSample $broken 'aln-a-tests' 'PASS' 7
    Check ((Save-TestHistory $broken) -and (New-TestHistory $path).Problem -eq '') 'an invalid file is replaced by a valid one'

    Set-Content -LiteralPath $path -Value '{"schema": 99, "suites": {}}' -Encoding ascii
    $newer = New-TestHistory $path
    $null = Add-SuiteSample $newer 'aln-a-tests' 'PASS' 7
    Check (-not (Save-TestHistory $newer) -and (Get-Content -Raw -LiteralPath $path).Contains('99')) 'a newer schema is left alone'
    Set-Content -LiteralPath $path -Value '{"schema": 1, "suites": {"aln-a-tests": [{"seconds": "x"}, {"seconds": -3}, {"seconds": 6}]}}' -Encoding ascii
    Check ((Get-DurationEstimate (New-TestHistory $path) 'aln-a-tests').Seconds -eq 6) 'bad samples are dropped'
    Check (@(Get-ChildItem -LiteralPath (Split-Path $path) -Filter '*.tmp').Count -eq 0) 'no partial file is left behind'

    # --- ETA from history covers the selected suites only
    $selected = 'aln-a-tests', 'aln-new-tests'
    $known = New-TestHistory $path
    $suites = @($selected | ForEach-Object { $e = Get-DurationEstimate $known $_; New-ProgressSuite $_ $e.Seconds $e.Known $e.Previous })
    $run = New-ProgressReporter $suites 0 'plain' $capture
    $eta = Get-ProgressEta $run 0
    Check ([Math]::Abs($eta.Seconds - 12) -lt 0.001 -and -not $eta.Confident) 'ETA of the selection only; the unknown suite is taken for a known one, with low confidence'
} finally {
    Remove-TestTempDirectory $fixture
}

# --- the timing report
$run = New-Run @(10, 10, $null, 5)
$times = @(@(0, 30, 'PASS'), @(30, 42, 'PASS'), @(42, 43, 'FAIL'), @(43, 48, 'PASS'))
for ($i = 0; $i -lt 4; $i++) {
    Start-ProgressSuite $run $i $times[$i][0]
    Complete-ProgressSuite $run $times[$i][2] $times[$i][1] 100
}
$report = Format-TimingReport $run 48 ([pscustomobject]@{ seconds = 40; at = '2026-11-24T10:00:00' })
$slowest = @($report | Where-Object { $_ -match '^\s+\d+\. ' })
Check ($slowest.Count -eq 4 -and $slowest[0].Contains('suite-0') -and $slowest[1].Contains('suite-1') -and $slowest[0].Contains('previous 10s')) 'slowest suites first, with their previous time'
Check (@($report | Where-Object { $_ -like 'WARNING: suite-0 took 30s, usually 10s*not a failure' }).Count -eq 1) 'a suite three times slower than usual is flagged'
Check (@($report | Where-Object { $_ -like 'WARNING: suite-1*' }).Count -eq 0) 'a small slowdown is not flagged'
Check (@($report | Where-Object { $_ -like 'Previous comparable run: 40s (2026-11-24T10:00:00); change +8s, +20.0%' }).Count -eq 1) 'change against the previous comparable run'
Check (@($report | Where-Object { $_ -match '^\s+suite-2\s+FAIL\s+1\.0s\s+100 checks$' }).Count -eq 1) 'every suite with its state, time and checks'
Check (@($report | Where-Object { $_ -eq 'Suites: 4 of 4 finished in 48s' }).Count -eq 1) 'finished count and total'

Write-Host "$script:checks checks, $script:failures failed"
exit $(if ($script:failures) { 1 } else { 0 })
