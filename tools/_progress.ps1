# Progress area, ETA and timing report of tools\test.ps1. Formatting and accounting only: callers pass the current time in
# seconds, so the same code runs against a stopwatch or synthetic time. Works in Windows PowerShell 5.1 and 7.

$script:ProgressMaxSeconds = 99 * 3600
$script:ProgressOverrun = 0.15      # a suite past its estimate is expected to need this share of its time again
$script:ProgressConfidence = 0.75   # share of the remaining time that must come from history for a plain ETA
$script:ProgressUnknown = 5         # seconds for a suite nothing is known about
$script:RegressionFactor = 1.5
$script:RegressionSeconds = 10
$script:ProgressEscape = [string][char]27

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

function Format-Clock($Seconds) {
    $span = [TimeSpan]::FromSeconds([Math]::Floor((ConvertTo-SafeSeconds $Seconds)))
    if ($span.TotalHours -ge 1) { return '{0}:{1:00}:{2:00}' -f [int][Math]::Floor($span.TotalHours), $span.Minutes, $span.Seconds }
    return '{0:00}:{1:00}' -f $span.Minutes, $span.Seconds
}

# --:-- without history, ~ when most of the remaining time is a guess.
function Format-Eta($Eta) {
    if ($null -eq $Eta -or $null -eq $Eta.Seconds) { return '--:--' }
    $value = [double]$Eta.Seconds
    if ([double]::IsNaN($value) -or [double]::IsInfinity($value)) { return '--:--' }
    return $(if ($Eta.Confident) { '' } else { '~' }) + (Format-Clock $value)
}

function Get-ProgressPercent([int]$Done, [int]$Total) {
    if ($Total -le 0) { return 0 }
    return [int][Math]::Floor([Math]::Max(0, [Math]::Min($Done, $Total)) * 100.0 / $Total)
}

function Format-ProgressBar([int]$Percent, [int]$Width) {
    $inner = [Math]::Max(1, $Width - 2)
    $filled = [int][Math]::Floor($inner * [Math]::Max(0, [Math]::Min(100, $Percent)) / 100.0)
    return '[' + ('=' * $filled) + ('-' * ($inner - $filled)) + ']'
}

# How the terminal can be drawn: block (cursor movement), line (carriage return only) or plain.
function Select-TerminalMode([string]$Animate, [string]$HostName, [bool]$Redirected, [bool]$VirtualTerminal, [int]$Width, [int]$Height, [bool]$Ci) {
    $drawn = if ($VirtualTerminal -and ($Height -le 0 -or $Height -ge 6)) { 'block' } else { 'line' }
    $mode, $reason = switch ($true) {
        ($Animate -eq '0') { 'plain', 'ALN_TEST_ANIMATE=0'; break }
        ($Animate -eq '1') { $drawn, 'ALN_TEST_ANIMATE=1'; break }
        $Ci { 'plain', 'CI'; break }
        ($HostName -in 'Windows PowerShell ISE Host', 'ServerRemoteHost', 'Default Host') { 'plain', 'the host cannot redraw'; break }
        ($Width -le 0) { 'plain', 'no window size'; break }
        $Redirected { 'plain', 'redirected output'; break }
        default { $drawn, 'terminal' }
    }
    return [pscustomobject]@{ Mode = $mode; Reason = $reason; Host = $HostName; Redirected = $Redirected; VirtualTerminal = $VirtualTerminal; Width = $Width }
}

function Get-TerminalMode {
    $redirected = $true
    $virtual = $false
    $width = 0
    $height = 0
    try { $redirected = [Console]::IsOutputRedirected } catch { $null = $_ }
    try { $virtual = [bool]$Host.UI.SupportsVirtualTerminal } catch { $null = $_ }
    try { $size = $Host.UI.RawUI.WindowSize; $width = $size.Width; $height = $size.Height } catch { $null = $_ }
    $ci = [bool]($env:CI -or $env:TF_BUILD -or $env:GITHUB_ACTIONS)
    return Select-TerminalMode "$env:ALN_TEST_ANIMATE" $Host.Name $redirected $virtual $width $height $ci
}

function Get-ConsoleWidth {
    try { $width = $Host.UI.RawUI.WindowSize.Width; if ($width -gt 0) { return [Math]::Max(10, $width - 1) } } catch { $null = $_ }
    return 100
}

# Redraws go to the host itself, so "test.ps1 *> file" never writes them to the file.
function New-ProgressWriter {
    return {
        param([string]$Text, [bool]$NoNewline)
        if ($NoNewline) { $Host.UI.Write($Text) } else { Write-Host $Text -ForegroundColor Cyan }
    }
}

function New-ProgressSuite([string]$Name, $Estimate = $null, [bool]$Known = $false, $Previous = $null) {
    [pscustomobject]@{ Name = $Name; Estimate = $Estimate; Known = $Known; Previous = $Previous
                       State = 'WAITING'; Start = 0.0; Seconds = 0.0; Checks = $null }
}

function New-ProgressReporter($Suites, [double]$Now, [string]$Mode, [scriptblock]$Write, [double]$Interval = 0) {
    if ($Interval -le 0) { $Interval = if ($Mode -eq 'plain') { 30 } else { 0.5 } }
    $list = @($Suites | ForEach-Object { if ($_ -is [string]) { New-ProgressSuite $_ } else { $_ } })
    [pscustomobject]@{
        Suites = $list
        Total = $list.Count
        Current = -1
        Checks = [long]0
        RunStart = $Now
        SuitesStart = $null
        Between = 0.0
        Stage = 'Preparing'
        Activity = ''
        Mode = $Mode
        Interval = $Interval
        LastEmit = $Now
        Drawn = @()
        Tick = 0
        Width = 0
        Write = $Write
    }
}

function Set-ProgressStage($R, [string]$Stage, [string]$Activity, [double]$Now) {
    $R.Stage = $Stage
    $R.Activity = $Activity
    $null = Update-Progress $R $Now -Force:($R.Mode -ne 'plain')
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

# Nothing is estimated while the test targets build, nor when history knows none of the remaining suites.
function Get-ProgressEta($R, [double]$Now) {
    $total = 0.0
    $known = 0.0
    $open = 0
    foreach ($suite in $R.Suites) {
        if ($suite.State -ne 'WAITING' -and $suite.State -ne 'RUNNING') { continue }
        $left = Get-SuiteRemaining $R $suite $Now
        $open++
        $total += $left
        if ($suite.Known) { $known += $left }
    }
    if ($R.Stage -eq 'Building' -or ($open -and $known -le 0)) { return [pscustomobject]@{ Seconds = $null; Confident = $false } }
    $confident = $total -le 0 -or $known / $total -ge $script:ProgressConfidence
    $finished = (Get-FinishedSuites $R).Count
    if ($finished) { $total += $open * $R.Between / $finished }
    return [pscustomobject]@{ Seconds = (ConvertTo-SafeSeconds $total); Confident = $confident }
}

function Get-ProgressSpinnerFrame([long]$Tick) { '|/-\'[[int](((($Tick % 4) + 4) % 4))] }

# Ninja's steps while building, else the finished suites. 99 at most: the area is gone before the run has a result.
function Get-RunPercent($R) {
    $percent = if ($R.Stage -ne 'Building') { Get-ProgressPercent (Get-FinishedSuites $R).Count $R.Total }
    elseif ($R.Activity -match '^(\d+)/(\d+) ') { Get-ProgressPercent $Matches[1] $Matches[2] }
    else { 0 }
    return [Math]::Min(99, $percent)
}

function Get-StateCount($R, [string]$State) {
    $passed = @($R.Suites | Where-Object { $_.State -eq 'PASS' }).Count
    if ($State -eq 'PASS') { return $passed }
    return (Get-FinishedSuites $R).Count - $passed
}

function Get-ProgressSubject($R, [double]$Now) {
    $suite = Get-RunningSuite $R
    if (-not $suite) { return $R.Activity }
    return '{0} ({1})' -f $suite.Name, (Format-Clock ($Now - $suite.Start))
}

function Limit-Text([string]$Text, [int]$Width) {
    if ($Text.Length -le $Width) { return $Text }
    if ($Width -le 3) { return $Text.Substring(0, [Math]::Max(0, $Width)) }
    return $Text.Substring(0, $Width - 3) + '...'
}

# The first part always stays, shortened if it must be; later ones are left out when they do not fit.
function Join-ProgressParts([string]$Label, [string[]]$Parts, [int]$Width) {
    $line = $Label.PadRight(11) + $Parts[0]
    if ($line.Length -gt $Width -and $Width -lt 30) { $line = $Parts[0] }
    $line = Limit-Text $line $Width
    foreach ($part in @($Parts | Select-Object -Skip 1)) {
        if ($line.Length + 3 + $part.Length -gt $Width) { break }
        $line += ' | ' + $part
    }
    return $line
}

function Get-ProgressBlock($R, [double]$Now, [int]$Width) {
    $percent = Get-RunPercent $R
    $tail = '{0}% {1}' -f $percent, (Get-ProgressSpinnerFrame $R.Tick)
    $room = [Math]::Min(32, $Width - $tail.Length - 1)
    $done = '{0}/{1}' -f (Get-FinishedSuites $R).Count, $R.Total
    return @(
        $(if ($room -ge 8) { (Format-ProgressBar $percent $room) + ' ' + $tail } else { Limit-Text $tail $Width })
        (Join-ProgressParts $R.Stage @((Get-ProgressSubject $R $Now)) $Width)
        (Join-ProgressParts 'Completed' @($done, "PASS $(Get-StateCount $R 'PASS')", "FAIL $(Get-StateCount $R 'FAIL')") $Width)
        (Join-ProgressParts 'Elapsed' @((Format-Clock ($Now - $R.RunStart)), "ETA $(Format-Eta (Get-ProgressEta $R $Now))") $Width)
    )
}

# One line for terminals without cursor movement and for redirected output; the name gives way first, then the counts.
function Format-ProgressLine($R, [double]$Now, [int]$Width = 0) {
    if ($Width -le 0) { $Width = [int]::MaxValue }
    $head = '{0}% | {1}/{2}' -f (Get-RunPercent $R), (Get-FinishedSuites $R).Count, $R.Total
    $time = '{0} | ETA {1}' -f (Format-Clock ($Now - $R.RunStart)), (Format-Eta (Get-ProgressEta $R $Now))
    $counts = 'PASS {0} | FAIL {1}' -f (Get-StateCount $R 'PASS'), (Get-StateCount $R 'FAIL')
    $parts = New-Object System.Collections.Generic.List[string]
    $parts.Add($head)
    $room = $Width - $head.Length - $time.Length - 6
    if ($room -ge $counts.Length + 15) { $room -= $counts.Length + 3 } else { $counts = '' }
    if ($room -ge 8) { $parts.Add((Limit-Text ('{0} {1}' -f $R.Stage, (Get-ProgressSubject $R $Now)) $room)) }
    if ($counts) { $parts.Add($counts) }
    $parts.Add($time)
    return Limit-Text ($parts -join ' | ') $Width
}

function Get-LineWidth($R) { if ($R.Width -gt 0) { $R.Width } else { Get-ConsoleWidth } }

# A window made narrower since the last drawing wraps the old lines, so they take more rows than they had.
function Get-DrawnRows($R, [int]$Width) {
    $rows = 0
    foreach ($length in $R.Drawn) { $rows += [Math]::Max(1, [int][Math]::Ceiling($length / [double]($Width + 1))) }
    return $rows
}

function Clear-Progress($R) {
    if ($null -eq $R -or -not $R.Drawn.Count) { return }
    $width = Get-LineWidth $R
    if ($R.Mode -eq 'block') { & $R.Write ("`r{0}[{1}A{0}[0J" -f $script:ProgressEscape, (Get-DrawnRows $R $width)) $true }
    else { & $R.Write ("`r" + (' ' * $width) + "`r") $true }
    $R.Drawn = @()
}

function Write-ProgressUpdate($R, [double]$Now) {
    $R.LastEmit = $Now
    if ($R.Mode -eq 'plain') { & $R.Write (Format-ProgressLine $R $Now) $false; return }
    $width = Get-LineWidth $R
    if ($R.Mode -eq 'line') {
        $text = '{0} {1}' -f (Get-ProgressSpinnerFrame $R.Tick), (Format-ProgressLine $R $Now ($width - 2))
        & $R.Write ("`r" + $text.PadRight($width)) $true
        $R.Drawn = @($width)
    } else {
        $escape = $script:ProgressEscape
        $lines = @(Get-ProgressBlock $R $Now $width)
        $colors = '36', '0', $(if (Get-StateCount $R 'FAIL') { '31' } else { '0' }), '0'
        $text = if ($R.Drawn.Count) { "`r{0}[{1}A" -f $escape, (Get-DrawnRows $R $width) } else { '' }
        for ($i = 0; $i -lt $lines.Count; $i++) { $text += "{0}[2K{0}[{1}m{2}{0}[0m`r`n" -f $escape, $colors[$i], $lines[$i] }
        & $R.Write ("$text$escape[0J") $true
        $R.Drawn = @($lines | ForEach-Object { $_.Length })
    }
    $R.Tick++
}

function Start-ProgressSuite($R, [int]$Index, [double]$Now) {
    $suite = $R.Suites[$Index]
    if ($null -eq $R.SuitesStart) { $R.SuitesStart = $Now }
    $suite.State = 'RUNNING'
    $suite.Start = $Now
    $R.Current = $Index
    $R.Stage = 'Running'
    $R.Activity = ''
    if ($R.Mode -ne 'plain') { Write-ProgressUpdate $R $Now }
}

function Update-Progress($R, [double]$Now, [switch]$Force) {
    if ($null -eq $R) { return $false }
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
    $total = ConvertTo-SafeSeconds $(if ($null -ne $R.SuitesStart) { $Now - $R.SuitesStart } else { 0 })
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

# 12/49 (24%) aln-rtc-tests.exe: ninja's own step count, and none before its first step.
function Format-BuildActivity([int]$Targets, $Status) {
    if (-not $Status) { return '{0} test target{1}' -f $Targets, $(if ($Targets -eq 1) { '' } else { 's' }) }
    $name = ($Status.Text -split '[\\/\s]')[-1]
    return ('{0}/{1} ({2}%) {3}' -f $Status.Done, $Status.Total, (Get-ProgressPercent $Status.Done $Status.Total), $name).TrimEnd()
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
