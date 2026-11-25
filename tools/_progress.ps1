# Progress line, build line and timing report of tools\test.ps1. Formatting and accounting only: callers pass the current
# time in seconds, so the same code runs against a stopwatch or synthetic time. Works in Windows PowerShell 5.1 and 7.

$script:ProgressMaxSeconds = 99 * 3600
$script:ProgressOverrun = 0.15      # a suite past its estimate is expected to need this share of its time again
$script:ProgressConfidence = 0.75   # share of the remaining time that must come from history for a plain ETA
$script:ProgressUnknown = 5         # seconds for a suite nothing is known about
$script:RegressionFactor = 1.5
$script:RegressionSeconds = 10

function Format-Count([double]$Value) { ([long][Math]::Max(0, [Math]::Floor($Value))).ToString('N0', [cultureinfo]::InvariantCulture) }

function ConvertTo-SafeSeconds($Seconds) {
    if ($null -eq $Seconds) { return 0.0 }
    $value = [double]$Seconds
    if ([double]::IsNaN($value) -or $value -lt 0) { return 0.0 }
    return [Math]::Min($value, [double]$script:ProgressMaxSeconds)
}

function Format-Elapsed($Seconds) {
    $whole = [long][Math]::Floor((ConvertTo-SafeSeconds $Seconds))
    $hours = [Math]::Floor($whole / 3600)
    $minutes = [Math]::Floor(($whole % 3600) / 60)
    $secs = $whole % 60
    if ($hours -gt 0) { return '{0}h {1:00}m {2:00}s' -f $hours, $minutes, $secs }
    if ($minutes -gt 0) { return '{0}m {1:00}s' -f $minutes, $secs }
    return '{0}s' -f $secs
}

function Format-ShortDuration($Seconds) {
    $value = ConvertTo-SafeSeconds $Seconds
    if ($value -lt 60) { return $value.ToString('0.0', [cultureinfo]::InvariantCulture) + 's' }
    return Format-Elapsed $value
}

# Rounded so the estimate does not flicker: 2 s steps under a minute, 30 s under ten minutes, whole minutes above.
function Format-Rounded($Seconds) {
    $value = ConvertTo-SafeSeconds $Seconds
    if ($value -lt 60) { return '{0}s' -f [Math]::Max(2, 2 * [Math]::Round($value / 2, [MidpointRounding]::AwayFromZero)) }
    $step = if ($value -lt 600) { 30 } else { 60 }
    $rounded = $step * [Math]::Round($value / $step, [MidpointRounding]::AwayFromZero)
    $hours = [Math]::Floor($rounded / 3600)
    $minutes = [Math]::Floor(($rounded % 3600) / 60)
    $secs = $rounded % 60
    if ($hours -gt 0) { return '{0}h {1:00}m' -f $hours, $minutes }
    if ($secs -gt 0) { return '{0}m {1:00}s' -f $minutes, $secs }
    return '{0}m' -f $minutes
}

function Format-Eta($Eta) {
    if ($null -eq $Eta -or $null -eq $Eta.Seconds) { return 'calculating' }
    $value = [double]$Eta.Seconds
    if ([double]::IsNaN($value) -or [double]::IsInfinity($value)) { return 'calculating' }
    if ($Eta.Confident) { return Format-Rounded $value }
    return '~{0} (low confidence)' -f (Format-Rounded $value)
}

function Format-Finish([datetime]$Now, $Eta) {
    if ($null -eq $Eta -or $null -eq $Eta.Seconds) { return '' }
    $end = $Now.AddSeconds((ConvertTo-SafeSeconds $Eta.Seconds))
    $days = ($end.Date - $Now.Date).Days
    $text = $end.ToString('HH:mm', [cultureinfo]::InvariantCulture)
    if ($days -gt 0) { $text += ' (+{0}d)' -f $days }
    if (-not $Eta.Confident) { $text = '~' + $text }
    return $text
}

function Get-ProgressPercent([int]$Done, [int]$Total) {
    if ($Total -le 0) { return 0 }
    return [int][Math]::Floor([Math]::Max(0, [Math]::Min($Done, $Total)) * 100.0 / $Total)
}

function Format-ProgressBar([int]$Percent, [int]$Width) {
    $inner = [Math]::Max(1, $Width - 2)
    $filled = [int][Math]::Floor($inner * [Math]::Max(0, [Math]::Min(100, $Percent)) / 100.0)
    return '[' + ('#' * $filled) + ('-' * ($inner - $filled)) + ']'
}

# A terminal that redraws a line: output not redirected and a console window size available. ALN_TEST_ANIMATE=1 or 0 forces it.
function Test-InteractiveConsole {
    switch ($env:ALN_TEST_ANIMATE) { '1' { return $true } '0' { return $false } }
    if ($Host.Name -in 'Windows PowerShell ISE Host', 'ServerRemoteHost') { return $false }
    try { if ([Console]::IsOutputRedirected) { return $false } } catch { return $false }
    try { return $Host.UI.RawUI.WindowSize.Width -gt 0 } catch { return $false }
}

function Get-ConsoleWidth {
    try { $width = $Host.UI.RawUI.WindowSize.Width; if ($width -gt 20) { return $width - 1 } } catch { $null = $_ }
    return 160
}

function New-ProgressWriter {
    return {
        param([string]$Text, [bool]$NoNewline)
        if ($NoNewline) { Write-Host $Text -NoNewline -ForegroundColor Cyan } else { Write-Host $Text -ForegroundColor Cyan }
    }
}

function New-ProgressSuite([string]$Name, $Estimate = $null, [bool]$Known = $false, $Previous = $null) {
    [pscustomobject]@{ Name = $Name; Estimate = $Estimate; Known = $Known; Previous = $Previous
                       State = 'WAITING'; Start = 0.0; Seconds = 0.0; Checks = $null }
}

function New-ProgressReporter($Suites, [double]$Now, [bool]$Interactive, [scriptblock]$Write, [double]$Interval = 0, [datetime]$StartClock = [datetime]::Now) {
    if ($Interval -le 0) { $Interval = if ($Interactive) { 0.5 } else { 30 } }
    $list = @($Suites | ForEach-Object { if ($_ -is [string]) { New-ProgressSuite $_ } else { $_ } })
    [pscustomobject]@{
        Suites = $list
        Total = $list.Count
        Current = -1
        Checks = [long]0
        RunStart = $Now
        StartClock = $StartClock
        Interactive = $Interactive
        Interval = $Interval
        LastEmit = $Now
        LineDirty = $false
        Tick = 0
        Width = 0
        Write = $Write
    }
}

function Get-FinishedSuites($R) { return , @($R.Suites | Where-Object { $_.State -ne 'WAITING' -and $_.State -ne 'RUNNING' }) }

function Get-RunningSuite($R) {
    if ($R.Current -ge 0 -and $R.Current -lt $R.Total -and $R.Suites[$R.Current].State -eq 'RUNNING') { return $R.Suites[$R.Current] }
    return $null
}

# Without history a suite is taken for a slow one of those that passed in this run, else of those history knows.
function Get-SuiteEstimate($R, $Suite) {
    if ($null -ne $Suite.Estimate) { return [double]$Suite.Estimate }
    $alike = @($R.Suites | Where-Object { $_.State -eq 'PASS' } | ForEach-Object { [double]$_.Seconds } | Sort-Object)
    if ($alike.Count -eq 0) { $alike = @($R.Suites | Where-Object { $_.Known } | ForEach-Object { [double]$_.Estimate } | Sort-Object) }
    if ($alike.Count -eq 0) { return [double]$script:ProgressUnknown }
    return [double]$alike[[int][Math]::Min($alike.Count - 1, [Math]::Floor($alike.Count * 0.75))]
}

function Get-SuiteRemaining($R, $Suite, [double]$Now) {
    if ($Suite.State -ne 'RUNNING' -and $Suite.State -ne 'WAITING') { return 0.0 }
    $estimate = Get-SuiteEstimate $R $Suite
    if ($Suite.State -eq 'WAITING') { return $estimate }
    $elapsed = ConvertTo-SafeSeconds ($Now - $Suite.Start)
    return [Math]::Max($estimate - $elapsed, $script:ProgressOverrun * $elapsed)
}

function Get-ProgressEta($R, [double]$Now) {
    $total = 0.0
    $known = 0.0
    foreach ($suite in $R.Suites) {
        $left = Get-SuiteRemaining $R $suite $Now
        $total += $left
        if ($suite.Known) { $known += $left }
    }
    return [pscustomobject]@{ Seconds = (ConvertTo-SafeSeconds $total); Confident = ($total -le 0 -or $known / $total -ge $script:ProgressConfidence) }
}

function Get-ProgressSpinnerFrame([long]$Tick) { '|/-\'[[int](((($Tick % 4) + 4) % 4))] }

# [######----] 60% | 57/95 suites | aln-local-pad-tests | Suite 25s of 30s | Total 3m 12s | ETA 2m 30s | Finish 17:45 | Checks 174,161
# The counts, Suite, Total and ETA always stay; the name is shortened, then the bar, Finish and Checks are left out to fit.
function Format-ProgressLine($R, [double]$Now, [int]$Width = 0) {
    if ($Width -le 0) { $Width = [int]::MaxValue }
    $done = (Get-FinishedSuites $R).Count
    $suite = Get-RunningSuite $R
    $percent = Get-ProgressPercent $done $R.Total
    $count = '{0}% | {1}/{2} suites' -f $percent, $done, $R.Total
    $elapsed = if ($suite) { ConvertTo-SafeSeconds ($Now - $suite.Start) } else { 0.0 }
    $suiteText = 'Suite {0}' -f (Format-Elapsed $elapsed)
    $expected = if ($suite -and $suite.Known) { ' of {0}' -f (Format-Rounded $suite.Estimate) } else { '' }
    $eta = Get-ProgressEta $R $Now
    $total = 'Total {0} | ETA {1}' -f (Format-Elapsed ($Now - $R.RunStart)), (Format-Eta $eta)

    $name = if ($suite) { $suite.Name } elseif ($done -ge $R.Total) { 'complete' } else { 'waiting' }
    $room = $Width - ('{0} |  | {1} | {2}' -f $count, $suiteText, $total).Length
    if ($name.Length -gt $room) { $name = if ($room -ge 8) { $name.Substring(0, $room - 3) + '...' } else { '' } }
    $line = if ($name) { '{0} | {1} | {2}' -f $count, $name, $suiteText } else { '{0} | {1}' -f $count, $suiteText }
    if ($expected -and $line.Length + $expected.Length + 3 + $total.Length -le $Width) { $line += $expected }
    $line += ' | ' + $total

    $barRoom = $Width - $line.Length - 1
    if ($barRoom -ge 8) { $line = (Format-ProgressBar $percent ([Math]::Min(22, $barRoom))) + ' ' + $line }
    $tail = New-Object System.Collections.Generic.List[string]
    $finish = Format-Finish $R.StartClock.AddSeconds((ConvertTo-SafeSeconds ($Now - $R.RunStart))) $eta
    if ($finish) { $tail.Add('Finish {0}' -f $finish) }
    if ($R.Checks -gt 0) { $tail.Add('Checks {0}' -f (Format-Count $R.Checks)) }
    foreach ($part in $tail) {
        if ($line.Length + 3 + $part.Length -gt $Width) { break }
        $line += ' | ' + $part
    }
    return $line
}

function Get-LineWidth($R) { if ($R.Width -gt 0) { $R.Width } else { Get-ConsoleWidth } }

function Clear-ProgressLine($R) {
    if ($null -eq $R -or -not $R.LineDirty) { return }
    & $R.Write ("`r" + (' ' * (Get-LineWidth $R)) + "`r") $true
    $R.LineDirty = $false
}

# Redraws one line in a terminal; otherwise writes a plain line, so a log or CI output gets no control characters.
function Write-ProgressText($R, [string]$Text) {
    if ($R.Interactive) {
        $width = Get-LineWidth $R
        if ($Text.Length -gt $width) { $Text = $Text.Substring(0, $width) }
        & $R.Write ("`r" + $Text.PadRight($width)) $true
        $R.LineDirty = $true
        return
    }
    & $R.Write $Text $false
}

function Write-ProgressUpdate($R, [double]$Now) {
    $R.LastEmit = $Now
    if ($R.Interactive) {
        $text = '{0} {1}' -f (Get-ProgressSpinnerFrame $R.Tick), (Format-ProgressLine $R $Now ((Get-LineWidth $R) - 2))
        $R.Tick++
        Write-ProgressText $R $text
        return
    }
    Write-ProgressText $R ('RUNNING ' + (Format-ProgressLine $R $Now))
}

function Start-ProgressSuite($R, [int]$Index, [double]$Now) {
    $suite = $R.Suites[$Index]
    $suite.State = 'RUNNING'
    $suite.Start = $Now
    $R.Current = $Index
    $R.LastEmit = $Now
    if ($R.Interactive) { Write-ProgressUpdate $R $Now }
}

function Update-Progress($R, [double]$Now, [switch]$Force) {
    if ($null -eq $R -or -not (Get-RunningSuite $R)) { return $false }
    if (-not $Force -and ($Now - $R.LastEmit) -lt ($R.Interval - 0.05)) { return $false }
    Write-ProgressUpdate $R $Now
    return $true
}

function Complete-ProgressSuite($R, [string]$State, [double]$Now, $Checks = $null) {
    $suite = Get-RunningSuite $R
    if (-not $suite) { return }
    $suite.Seconds = ConvertTo-SafeSeconds ($Now - $suite.Start)
    $suite.State = $State
    if ($null -ne $Checks) {
        $suite.Checks = [long]$Checks
        $R.Checks += [long]$Checks
    }
}

function Get-SlowestSuites($R, [int]$Count = 10) {
    $finished = Get-FinishedSuites $R
    $ranked = @($finished | Sort-Object -Property @{ Expression = 'Seconds'; Descending = $true }, @{ Expression = 'Name'; Descending = $false })
    return , @($ranked | Select-Object -First $Count)
}

# Suites that passed clearly slower than their own history: diagnostic only.
function Get-Regressions($R) {
    return , @($R.Suites | Where-Object {
            $_.State -eq 'PASS' -and $_.Known -and $_.Seconds -gt $_.Estimate * $script:RegressionFactor -and $_.Seconds - $_.Estimate -ge $script:RegressionSeconds
        })
}

function Format-Change([double]$Seconds, [double]$Previous) {
    $delta = $Seconds - $Previous
    $sign = if ($delta -lt 0) { '-' } else { '+' }
    $percent = if ($Previous -gt 0) { (100.0 * [Math]::Abs($delta) / $Previous).ToString('0.0', [cultureinfo]::InvariantCulture) } else { '0.0' }
    return '{0}{1}, {0}{2}%' -f $sign, (Format-Elapsed ([Math]::Abs($delta))), $percent
}

# Every suite in run order, the slowest ones, slower than usual ones and the change since the last comparable run.
function Format-TimingReport($R, [double]$Now, $PreviousRun = $null) {
    $total = ConvertTo-SafeSeconds ($Now - $R.RunStart)
    $finished = Get-FinishedSuites $R
    $width = [Math]::Max(20, [int]($R.Suites | ForEach-Object { $_.Name.Length } | Measure-Object -Maximum).Maximum)
    $lines = New-Object System.Collections.Generic.List[string]
    foreach ($suite in $finished) {
        $line = ('  {0,-' + $width + '} {1,-5} {2,9}') -f $suite.Name, $suite.State, (Format-ShortDuration $suite.Seconds)
        if ($null -ne $suite.Checks) { $line += '  {0} checks' -f (Format-Count $suite.Checks) }
        $lines.Add($line)
    }
    $lines.Add(('Suites: {0} of {1} finished in {2}' -f $finished.Count, $R.Total, (Format-Elapsed $total)))
    $slowest = Get-SlowestSuites $R 10
    if ($slowest.Count) {
        $lines.Add('Slowest suites')
        $rank = 1
        foreach ($suite in $slowest) {
            $share = if ($total -gt 0) { (100.0 * $suite.Seconds / $total).ToString('0.0', [cultureinfo]::InvariantCulture) + '%' } else { '' }
            $line = ('  {0,2}. {1,-' + $width + '} {2,10} {3,7}') -f $rank, $suite.Name, (Format-Elapsed $suite.Seconds), $share
            if ($null -ne $suite.Previous) { $line += '   previous {0}' -f (Format-Elapsed $suite.Previous) }
            $lines.Add($line)
            $rank++
        }
    }
    foreach ($suite in (Get-Regressions $R)) {
        $lines.Add(('WARNING: {0} took {1}, usually {2} ({3}); not a failure' -f $suite.Name, (Format-Elapsed $suite.Seconds), (Format-Elapsed $suite.Estimate), (Format-Change $suite.Seconds $suite.Estimate)))
    }
    if ($null -ne $PreviousRun) {
        $lines.Add(('Previous comparable run: {0} ({1}); change {2}' -f (Format-Elapsed $PreviousRun.seconds), $PreviousRun.at, (Format-Change $total $PreviousRun.seconds)))
    }
    return , $lines.ToArray()
}

# ---- the test build

function Get-NinjaStatus([string[]]$Lines) {
    for ($i = $Lines.Count - 1; $i -ge 0; $i--) {
        if ($Lines[$i] -match '^\[(\d+)/(\d+)\]\s*(.*)$') {
            return [pscustomobject]@{ Done = [int]$Matches[1]; Total = [int]$Matches[2]; Text = $Matches[3].Trim() }
        }
    }
    return $null
}

# Building 22 test targets | ninja [12/49] 24% | 1m 05s | Linking CXX executable bin\aln-rtc-tests.exe
# The percentage is ninja's own step count; before its first step there is none.
function Format-BuildLine([int]$Targets, $Status, [double]$Seconds, [int]$Width = 0) {
    if ($Width -le 0) { $Width = [int]::MaxValue }
    $head = 'Building {0} test target{1}' -f $Targets, $(if ($Targets -eq 1) { '' } else { 's' })
    $time = Format-Elapsed $Seconds
    if (-not $Status) { $line = '{0} | {1} | waiting for ninja' -f $head, $time }
    else { $line = '{0} | ninja [{1}/{2}] {3}% | {4}' -f $head, $Status.Done, $Status.Total, (Get-ProgressPercent $Status.Done $Status.Total), $time }
    if ($Status -and $Status.Text) {
        $room = $Width - $line.Length - 3
        if ($room -ge 12) { $line += ' | ' + $(if ($Status.Text.Length -gt $room) { $Status.Text.Substring(0, $room - 3) + '...' } else { $Status.Text }) }
    }
    if ($line.Length -gt $Width) { $line = $line.Substring(0, $Width) }
    return $line
}

# The end of a file another process is still writing.
function Read-TextTail([string]$Path, [int]$Bytes = 16384) {
    try {
        $stream = New-Object System.IO.FileStream($Path, [IO.FileMode]::Open, [IO.FileAccess]::Read, ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
    } catch { return , @() }
    try {
        $start = [Math]::Max([long]0, $stream.Length - $Bytes)
        $null = $stream.Seek($start, [IO.SeekOrigin]::Begin)
        $buffer = New-Object byte[] ($stream.Length - $start)
        $read = $stream.Read($buffer, 0, $buffer.Length)
        $lines = @(([Text.Encoding]::UTF8.GetString($buffer, 0, $read)) -split "\r?\n")
        if ($start -gt 0 -and $lines.Count -gt 1) { $lines = @($lines[1..($lines.Count - 1)]) }
        return , $lines
    } finally { $stream.Dispose() }
}
