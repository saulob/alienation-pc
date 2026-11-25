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

function New-Run([object[]]$Estimates, [bool]$Interactive = $false, [datetime]$Clock = [datetime]'2026-11-25T10:00:00') {
    $suites = @()
    for ($i = 0; $i -lt $Estimates.Count; $i++) {
        $known = $null -ne $Estimates[$i]
        $suites += New-ProgressSuite ("suite-$i") $Estimates[$i] $known $(if ($known) { $Estimates[$i] } else { $null })
    }
    $script:writes.Clear()
    return New-ProgressReporter $suites 0 $Interactive $capture -StartClock $Clock
}

# --- durations
Check ((Format-Elapsed 0) -eq '0s' -and (Format-Elapsed 59.9) -eq '59s' -and (Format-Elapsed 61) -eq '1m 01s' -and (Format-Elapsed 3725) -eq '1h 02m 05s') 'elapsed time format'
Check ((Format-Elapsed -5) -eq '0s' -and (Format-Elapsed ([double]::NaN)) -eq '0s' -and (Format-Elapsed 1e9) -eq '99h 00m 00s') 'negative, NaN and absurd durations are clamped'
Check ((Format-Rounded 0.4) -eq '2s' -and (Format-Rounded 95) -eq '1m 30s' -and (Format-Rounded 700) -eq '12m') 'ETA rounding steps'
Check ((Format-Finish ([datetime]'2026-11-25T23:50:00') ([pscustomobject]@{ Seconds = 1200; Confident = $true })) -eq '00:10 (+1d)') 'finish time past midnight names the day'
Check ((Format-Finish ([datetime]'2026-11-25T10:00:00') ([pscustomobject]@{ Seconds = 60; Confident = $false })) -eq '~10:01') 'an unsure finish time is marked'

# --- ETA without history: every suite unknown, low confidence, never negative
$run = New-Run @($null, $null, $null, $null)
Start-ProgressSuite $run 0 0
$eta = Get-ProgressEta $run 1
Check ($eta.Seconds -eq 4 * $script:ProgressUnknown - 1 -and -not $eta.Confident) 'no history: unknown suites, low confidence'
Check ((Format-Eta $eta) -like '~* (low confidence)') 'low confidence is shown'
$eta = Get-ProgressEta $run 500
Check ($eta.Seconds -gt 0) 'a suite far past its estimate keeps a positive ETA'

# --- ETA with history: only the selected suites, confident
$run = New-Run @(10, 20, 30, 40)
Start-ProgressSuite $run 0 0
$eta = Get-ProgressEta $run 4
Check ([Math]::Abs($eta.Seconds - 96) -lt 0.001 -and $eta.Confident) 'remaining time from history: 6 + 20 + 30 + 40'
$line = Format-ProgressLine $run 4 0
Check ($line.Contains('0% | 0/4 suites | suite-0 | Suite 4s of 10s | Total 4s | ETA 1m 30s')) "progress line with history: $line"
Check ($line.Contains('Finish 10:01')) 'finish time from the run start clock and the ETA'
$eta = Get-ProgressEta $run 50
Check ([Math]::Abs($eta.Seconds - (0.15 * 50 + 90)) -lt 0.001) 'an overrunning suite expects 15% of its time again'

# --- counts, bar and checks as suites finish
Complete-ProgressSuite $run 'PASS' 9 360
Start-ProgressSuite $run 1 9
Complete-ProgressSuite $run 'FAIL' 10 $null
Start-ProgressSuite $run 2 10
$line = Format-ProgressLine $run 12 0
Check ($line.StartsWith('[##########----------] 50% | 2/4 suites | suite-2')) "bar and counts after two suites: $line"
Check ($line.Contains('Checks 360') -and $run.Checks -eq 360) 'checks of finished suites are counted'
Check ((Get-FinishedSuites $run).Count -eq 2 -and (Get-RunningSuite $run).Name -eq 'suite-2') 'finished and running suites'

# --- every width: the line fits, the essentials stay, extras drop out first
foreach ($width in 60, 80, 100, 140, 220) {
    $line = Format-ProgressLine $run 12 $width
    Check ($line.Length -le $width) "line fits $width columns ($($line.Length))"
    Check ($line.Contains('2/4 suites') -and $line.Contains('Suite 2s') -and $line.Contains('Total 12s') -and $line.Contains('ETA ')) "essentials at $width columns"
}
Check (-not (Format-ProgressLine $run 12 60).Contains('[#')) 'no bar in a narrow terminal'
Check ((Format-ProgressLine $run 12 220).Contains('[#') -and (Format-ProgressLine $run 12 220).Contains('Finish')) 'bar and finish time in a wide terminal'
$long = New-Run @(5)
$long.Suites[0].Name = 'aln-a-very-long-suite-name-that-cannot-fit-in-a-narrow-terminal-tests (PowerShell 7)'
Start-ProgressSuite $long 0 0
$line = Format-ProgressLine $long 1 70
Check ($line.Length -le 70 -and $line.Contains('...')) "a long suite name is shortened: $line"

# --- an unknown suite is estimated from what passed, never from a failure that ended at once
$run = New-Run @($null, $null, $null)
Start-ProgressSuite $run 0 0
Complete-ProgressSuite $run 'FAIL' 0.1
Check ((Get-SuiteEstimate $run $run.Suites[2]) -eq $script:ProgressUnknown) 'a quick failure is not an estimate'
Start-ProgressSuite $run 1 1
Complete-ProgressSuite $run 'PASS' 9
Check ((Get-SuiteEstimate $run $run.Suites[2]) -eq 8) 'an unknown suite takes a passed suite''s time'

# --- writing: a redrawn line in a terminal, plain throttled lines otherwise
$run = New-Run @(10, 10) $true
$run.Width = 50
Start-ProgressSuite $run 0 0
$first = $script:writes[$script:writes.Count - 1]
Check ($first.NoNewline -and $first.Text.StartsWith("`r") -and $first.Text.Length -eq 51 -and $run.LineDirty) 'a terminal gets one redrawn line of its width'
Check (-not (Update-Progress $run 0.2)) 'redraws are throttled to two a second'
Check ((Update-Progress $run 0.6)) 'the line is redrawn while a suite runs'
$frames = @($script:writes | ForEach-Object { $_.Text.Substring(1, 1) })
Check ($frames.Count -ge 2 -and $frames[0] -ne $frames[1]) 'the activity indicator turns'
Clear-ProgressLine $run
$last = $script:writes[$script:writes.Count - 1]
Check ($last.NoNewline -and $last.Text.Trim() -eq '' -and -not $run.LineDirty) 'the line is cleared before other output'
Clear-ProgressLine $run
Check ($script:writes[$script:writes.Count - 1] -eq $last) 'a clean line is not cleared again'

$run = New-Run @(100) $false
Start-ProgressSuite $run 0 0
Check ($script:writes.Count -eq 0) 'redirected output: nothing at the start of a suite'
Check (-not (Update-Progress $run 29)) 'redirected output: nothing before 30 s'
Check ((Update-Progress $run 30)) 'redirected output: a line every 30 s'
$plain = $script:writes[0]
Check (-not $plain.NoNewline -and $plain.Text.StartsWith('RUNNING ') -and -not $plain.Text.Contains("`r") -and $plain.Text -notmatch '\x1b') 'redirected output has no control characters'
Complete-ProgressSuite $run 'PASS' 31
Check (-not (Update-Progress $run 90)) 'nothing is written once no suite runs'

$saved = $env:ALN_TEST_ANIMATE
try {
    $env:ALN_TEST_ANIMATE = '1'; $on = Test-InteractiveConsole
    $env:ALN_TEST_ANIMATE = '0'; $off = Test-InteractiveConsole
    Check ($on -and -not $off) 'ALN_TEST_ANIMATE forces the mode'
} finally { $env:ALN_TEST_ANIMATE = $saved }

# --- the build line: ninja's own counts only
$status = Get-NinjaStatus @('ninja: Entering directory', '[3/49] Building C object a.obj', '[12/49] Linking CXX executable bin\aln-rtc-tests.exe', 'warning: something')
Check ($status.Done -eq 12 -and $status.Total -eq 49 -and $status.Text -like 'Linking*') 'the last ninja step is read'
Check ($null -eq (Get-NinjaStatus @('ninja: no work to do.'))) 'no step, no status'
$line = Format-BuildLine 22 $status 65 0
Check ($line.StartsWith('Building 22 test targets | ninja [12/49] 24% | 1m 05s | Linking')) "build line: $line"
$line = Format-BuildLine 1 $null 3 0
Check ($line -eq 'Building 1 test target | 3s | waiting for ninja' -and -not $line.Contains('%')) 'no percentage before ninja reports a step'
Check ((Format-BuildLine 22 $status 65 40).Length -le 40) 'the build line fits the terminal'

$work = Join-Path ([IO.Path]::GetTempPath()) "aln-progress-tests-$PID"
New-Item -ItemType Directory -Force -Path $work | Out-Null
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
    $run = New-ProgressReporter $suites 0 $false $capture
    $eta = Get-ProgressEta $run 0
    Check ([Math]::Abs($eta.Seconds - 12) -lt 0.001 -and -not $eta.Confident) 'ETA of the selection only; the unknown suite is taken for a known one, with low confidence'
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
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
