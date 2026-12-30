# tools\_validation.ps1 on synthetic runs, then tools\test.ps1 itself on a copied tree whose suite table holds small
# synthetic scripts. Everything lives in a temporary folder owned by this test: no build, network, game or window.
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'tools\_progress.ps1')
. (Join-Path $root 'tools\_test_history.ps1')
. (Join-Path $root 'tools\_validation.ps1')
. (Join-Path $root 'tools\_powershell.ps1')
. (Join-Path $PSScriptRoot 'support\test_temp_dir.ps1')

$script:checks = 0
$script:failures = 0
function Check([bool]$Passed, [string]$Name) {
    $script:checks++
    if (-not $Passed) {
        $script:failures++
        Write-Host "FAIL: $Name" -ForegroundColor Red
    }
}

$shell = (Get-Process -Id $PID).Path
$utf8 = New-Object Text.UTF8Encoding($false)
$escape = [string][char]27
$accents = 'a' + [char]0x00e7 + [char]0x00e3 + 'o ' + [char]0x65e5 + [char]0x672c
$fixture = New-TestTempDirectory 'aln-validation-tests' $root
$work = $fixture.Path
$reports = Join-Path $work 'reports'

function Check-Equal([string]$Name, $Expected, $Observed, [string]$More = '') {
    Check ("$Observed" -ceq "$Expected") "${Name}: expected '$Expected', observed '$Observed' $More"
}

function Read-Text([string]$Path) {
    $reader = New-Object IO.StreamReader([IO.File]::Open($Path, 'Open', 'Read', 'ReadWrite'))
    try { return $reader.ReadToEnd() } finally { $reader.Dispose() }
}
function Get-RunText([string]$Name, [string]$File = 'validation.log') { return Read-Text (Join-Path $reports "$Name\$File") }

function Start-TestRun([string[]]$Names, [string]$Root = $reports, [string]$Filter = '', [int]$Issue = 0) {
    $number = 0
    $suites = @(foreach ($name in $Names) { $number++; New-ValidationSuite $number 'Synthetic' $name $name })
    $facts = [ordered]@{ Project = 'Test'; Version = '1.2.3'; Branch = 'main'; Commit = 'abc'; Changes = 'none'; Command = 'test.ps1' }
    Start-Validation $work $Root $facts (New-ValidationSelection $Filter $Issue $suites.Count 10) $suites
    return , $suites
}

function Complete-TestSuite($Suite, [string]$Status, [string[]]$Lines, $Code = 0, [long]$Checks = 0) {
    Start-ValidationSuite $Suite
    Write-Validation $Lines
    $Suite.Checks = $Checks
    Complete-ValidationSuite $Suite $Status 1.5 $Code $Lines
}

try {
    # --- run folders
    foreach ($expected in 'run_001', 'run_002') {
        $suites = Start-TestRun @('a')
        Complete-TestSuite $suites[0] 'PASS' @("output of $expected")
        $null = Complete-Validation
        Publish-ValidationLatest $reports $script:Validation.Directory
        Check ($script:Validation.Name -eq $expected -and $script:Validation.Log -eq "reports\$expected\validation.log") "$expected is created, with its relative path"
    }
    Check ((Get-RunText 'run_001').Contains('output of run_001')) 'an earlier run is kept'
    Check ((Get-RunText 'latest').Contains('output of run_002') -and (Get-RunText 'latest' 'suites\001-a.log').Contains('output of run_002')) 'latest is the last run'
    New-Item -ItemType Directory -Path (Join-Path $reports 'run_999'), (Join-Path $reports 'run_old') | Out-Null
    $next = New-ValidationRunDirectory $reports
    $next.Writer.Dispose()
    Check ($next.Name -eq 'run_1000') 'numbers go on after 999'

    # --- simultaneous runs: own folders, and latest from one of them
    $shared = Join-Path $work 'shared'
    $code = {
        param($Tools, $Work, $Shared, $Worker)
        foreach ($name in '_progress.ps1', '_test_history.ps1', '_validation.ps1') { . (Join-Path $Tools $name) }
        foreach ($round in 1..3) {
            $suite = New-ValidationSuite 1 'Synthetic' 'a' 'a'
            Start-Validation $Work $Shared ([ordered]@{ Project = 'Test'; Version = '1'; Commit = "worker$Worker-$round" }) (New-ValidationSelection '' 0 1 1) @($suite)
            Start-ValidationSuite $suite
            Write-Validation "worker$Worker-$round"
            Complete-ValidationSuite $suite 'PASS' 0.1 0
            $null = Complete-Validation
            Publish-ValidationLatest $Shared $script:Validation.Directory 20
            $script:Validation.Name + $script:Validation.WriteProblem
        }
    }
    $jobs = @(foreach ($worker in 1..4) {
            $job = [powershell]::Create().AddScript($code).AddArgument((Join-Path $root 'tools')).AddArgument($work).AddArgument($shared).AddArgument($worker)
            [pscustomobject]@{ Shell = $job; Wait = $job.BeginInvoke() }
        })
    $names = @(foreach ($job in $jobs) { $job.Shell.EndInvoke($job.Wait); $job.Shell.Dispose() })
    Check ($names.Count -eq 12 -and @($names | Select-Object -Unique).Count -eq 12) "four simultaneous writers get twelve folders ($($names -join ' '))"
    $json = Read-Text (Join-Path $shared 'latest\summary.json') | ConvertFrom-Json
    $same = @('validation.log', 'summary.txt', 'suites\001-a.log' | Where-Object { (Read-Text (Join-Path $shared "latest\$_")).Contains($json.commit) })
    Check ($same.Count -eq 3 -and (Read-Text (Join-Path $shared "$($json.run)\validation.log")) -eq (Read-Text (Join-Path $shared 'latest\validation.log'))) 'latest holds the files of one run only'
    Check (@(Get-ChildItem -LiteralPath $shared | Where-Object { $_.Name -notmatch '^(run_\d+|latest)$' }).Count -eq 0) 'and nothing temporary is left'

    $suites = Start-TestRun @('a')
    Complete-TestSuite $suites[0] 'PASS' @('newer')
    $null = Complete-Validation
    $reader = [IO.File]::Open((Join-Path $reports 'latest\validation.log'), 'Open', 'Read', 'Read')
    $refused = $false
    try { Publish-ValidationLatest $reports $script:Validation.Directory 1 } catch { $refused = $true } finally { $reader.Dispose() }
    Check ($refused -and (Get-RunText 'latest').Contains('output of run_002') -and (Get-RunText 'latest' 'summary.json').Contains('"run_002"')) 'a latest that is in use stays the earlier run, whole'
    Publish-ValidationLatest $reports $script:Validation.Directory
    Check ((Get-RunText 'latest').Contains('newer')) 'and is replaced once it is free'

    # --- accounting, reports and JSON
    $suites = Start-TestRun @('tests\a_tests.ps1', 'tests\b_tests.ps1', 'c', 'd', 'e') -Filter 'some text'
    Complete-TestSuite $suites[0] 'PASS' @('12 checks passed', 'warning: old option', 'REPORT load | waits', 'REPORT      | 9 -> 1', 'REPORTED') 0 12
    Add-ValidationSkippedPart $suites[0] 'skipped: rsync is not installed'
    Add-ValidationSkippedPart $suites[0] 'skipped: rsync is not installed'
    Complete-TestSuite $suites[1] 'FAIL' @('ok 1', 'FAIL: seats stay assigned', '  expected: 2', 'FAILED: 1 of 9 checks') 1 9
    Complete-TestSuite $suites[2] 'TIMEOUT' @('started', 'TIMEOUT: stopped after 2 s') 124
    Add-ValidationProblem 'build of the test targets' 'ninja exit code 1' @('FAILED: src/a.obj', 'src/a.cpp:12:5: error: unknown type name ''x''', 'src/a.cpp:12:5: error: unknown type name ''x''')
    Complete-TestSuite $suites[3] 'NOT BUILT' @('did not build') 127
    $during = Get-RunText $script:Validation.Name 'summary.json' | ConvertFrom-Json
    Check ($during.result -eq 'RUNNING' -and (Get-RunText $script:Validation.Name).Contains('seats stay assigned')) 'the log is written while the run goes on, and says it is running'
    $code = Complete-Validation
    $totals = Get-ValidationTotals
    Check ($code -eq 1 -and $totals.passed -eq 1 -and $totals.failed -eq 1 -and $totals.timedOut -eq 1 -and $totals.notBuilt -eq 1 -and $totals.notRun -eq 1) 'each suite is counted once, under one state'
    Check ($totals.failures -eq 3 -and $totals.checks -eq 21 -and $totals.skippedParts -eq 1) 'a failed build is one failure, checks and skipped parts are not repeated'
    $json = Get-RunText $script:Validation.Name 'summary.json' | ConvertFrom-Json
    Check ($json.result -eq 'FAIL' -and $json.exitCode -eq 1 -and @($json.suites).Count -eq 5 -and @($json.failures).Count -eq 3 -and $json.selection.partial -and $json.selection.filter -eq 'some text') 'summary.json tells the same'
    Check (($json.suites[0].report -join '/') -ceq 'load | waits/     | 9 -> 1' -and @($json.suites[1].report).Count -eq 0) 'with the tables a suite reports'
    Check ($json.suites[1].log -eq 'suites/002-tests-b-tests.ps1.log' -and $null -eq $json.suites[4].log -and @($json.warnings).Count -eq 1) 'with relative log names and the warnings'
    $summary = Get-RunText $script:Validation.Name 'summary.txt'
    Check ($summary.Contains('FAIL tests\b_tests.ps1: seats stay assigned') -and $summary.Contains('src/a.cpp:12: unknown type name') -and $summary.Contains('rsync is not installed') -and $summary -match 'Report of tests\\a_tests\.ps1\r?\n  load \| waits\r?\n       \| 9 -> 1\r?\n') "summary.txt names every cause and has the tables: $summary"
    $final = @(Get-ValidationFinalLines 80)
    Check ($final[0].Text.StartsWith('FAIL  1/5 suites | 3 failures | ') -and $final[0].Text.EndsWith(' | partial') -and $final[0].Color -eq 'Red') "the first line has the result: $($final[0].Text)"
    Check (@($final | Where-Object { $_.Text -eq 'Failed  b_tests.ps1' }).Count -eq 1 -and @($final | Where-Object { $_.Text -eq 'Reason  src/a.cpp:12: unknown type name ''x''' }).Count -eq 1) 'the failures have their first cause'
    Check ($final[-1].Text -eq "Log: $(Join-Path $script:Validation.Directory 'validation.log')" -and $final.Count -le 11 -and @($final | Where-Object { $_.Text -match 'expected: 2' }).Count -eq 0) 'the log comes last and its details stay there'

    foreach ($count in 0, 1) {
        $suites = Start-TestRun @(@('only') | Select-Object -First $count)
        if ($count) { Complete-TestSuite $suites[0] 'PASS' @('1 checks') 0 1 }
        $code = Complete-Validation
        $json = Get-RunText $script:Validation.Name 'summary.json' | ConvertFrom-Json
        Check ($json.suites -is [array] -and $json.suites.Count -eq $count -and $json.failures -is [array] -and $code -eq 1 - $count) "valid JSON with $count suites, and a run of nothing is not a pass"
    }
    $final = @(Get-ValidationFinalLines)
    Check ($final.Count -eq 2 -and $final[0].Text -match '^PASS  1/1 suites \| 1 check \| \d+s$' -and $final[0].Color -eq 'Green') "a passing run is two lines: $(@($final | ForEach-Object { $_.Text }) -join ' / ')"
    $final = @(Get-ValidationFinalLines 24)
    Check ($final[0].Text -eq 'PASS  1/1 suites' -and $final[-1].Text -eq "Log: $(Join-Path $script:Validation.Directory 'validation.log')" -and -not $final[-1].Color) "a narrow terminal loses whole parts of the result, never the path of the log: $($final[0].Text)"
    $suites = Start-TestRun @(1..6 | ForEach-Object { "s$_" }) -Issue 26
    foreach ($suite in $suites) { Complete-TestSuite $suite 'FAIL' @("FAIL: cause $($suite.Name)") 1 }
    $null = Complete-Validation
    $final = @(Get-ValidationFinalLines)
    Check (@($final | Where-Object { $_.Text -like 'Failed *' }).Count -eq 3 -and @($final | Where-Object { $_.Text -eq '+3 more in the log' }).Count -eq 1) 'many failures are a short list'
    $json = Get-RunText $script:Validation.Name 'summary.json' | ConvertFrom-Json
    Check ($json.selection.kind -eq 'issue' -and $json.selection.issue -eq 26 -and (Get-RunText $script:Validation.Name).Contains('issue 26 (6 of 10 suites)')) 'a selection by issue is reported like a filter'

    $suites = Start-TestRun @('a', 'b')
    $script:Validation.NotRun.Add([pscustomobject]@{ Name = 'optional part'; Reason = 'its tool is not installed' })
    foreach ($suite in $suites) { Complete-TestSuite $suite 'PASS' @('ok') }
    $code = Complete-Validation
    $final = @(Get-ValidationFinalLines | ForEach-Object { $_.Text }) -join ' / '
    Check ($code -eq 0 -and $final -match '^PASS  2/2 suites \| \d+s / Not run  1 suite / Log: ' -and (Get-RunText $script:Validation.Name).Contains('optional part: its tool is not installed')) "an optional part that did not run is counted apart: $final"

    # --- names and output
    $suites = Start-TestRun @('same suite', 'same suite')
    Complete-TestSuite $suites[0] 'PASS' @("${escape}[32mgreen${escape}[0m", "half`rwhole", $accents, '')
    Complete-TestSuite $suites[1] 'PASS' @('second')
    $null = Complete-Validation
    $first = Get-RunText $script:Validation.Name 'suites\001-same-suite.log'
    Check ($first.Contains($accents) -and (Get-RunText $script:Validation.Name 'suites\002-same-suite.log').Contains('second')) 'one program twice has two logs, in UTF-8'
    Check ($first.Contains('green') -and $first -notmatch '\x1b' -and $first -notmatch "`r(?!`n)") 'no colours and no control characters'
    Check (([IO.File]::ReadAllBytes((Join-Path $script:Validation.Directory 'validation.log')))[0] -eq [byte][char]'T') 'without a byte order mark'

    # --- reports that cannot be written
    $file = Join-Path $work 'a-file'
    [IO.File]::WriteAllText($file, 'x')
    $suites = Start-TestRun @('a') (Join-Path $file 'reports')
    Complete-TestSuite $suites[0] 'PASS' @('x')
    $code = Complete-Validation
    Check ($code -eq 0 -and @(Get-ValidationFinalLines | Where-Object { $_.Text -like 'Log incomplete*' }).Count -eq 1) 'a run without reports keeps its result and says so'
    $suites = Start-TestRun @('a')
    $script:Validation.Writer.Dispose()
    Complete-TestSuite $suites[0] 'FAIL' @('FAIL: x') 1
    Check ((Complete-Validation) -eq 1 -and $script:Validation.WriteProblem -and (Get-RunText $script:Validation.Name 'summary.txt').StartsWith('FAIL')) 'a log that breaks during the run hides no failure'

    # --- output of a program that is still writing it
    $path = Join-Path $work 'out.txt'
    $bytes = $utf8.GetBytes("one`r`n$accents`npart")
    $cut = 9
    $stream = [IO.File]::Open($path, 'Create', 'Write', 'ReadWrite')
    try {
        $reader = New-OutputReader $path
        $stream.Write($bytes, 0, $cut); $stream.Flush()
        Check (((Read-OutputLines $reader) -join '|') -eq 'one') 'only whole lines are read'
        $stream.Write($bytes, $cut, $bytes.Length - $cut); $stream.Flush()
        Check (((Read-OutputLines $reader) -join '|') -eq $accents) 'a character written in two pieces stays whole'
        Check (((Read-OutputLines $reader -End) -join '|') -eq 'part' -and $reader.Lines.Count -eq 3) 'the end needs no line break'
    } finally { $stream.Dispose() }
    [IO.File]::WriteAllBytes($path, [byte[]](0x61, 0x87, 0x0a))
    Check ((Read-OutputLines (New-OutputReader $path 850) -End)[0] -eq ('a' + [char]0x00e7)) 'output in the console code page is converted'
    [IO.File]::WriteAllText($path, (('x' * 99 + "`n") * 40000), $utf8)
    Check ((Read-OutputLines (New-OutputReader $path) -End).Count -eq 40000) 'four megabytes are read whole'
    Check ((Read-OutputLines (New-OutputReader (Join-Path $work 'none')) -End).Count -eq 0) 'a missing file is no output'

    # --- sanitising. Markers are put together here so this file holds nothing that looks like a secret.
    $name = [Environment]::UserName
    $dash = '-' * 5
    $begin = "${dash}BEGIN RSA PRIVATE KEY$dash"
    $end = "${dash}END RSA PRIVATE KEY$dash"
    $repo = 'S:\Some Folder\project-x'
    $protector = New-ValidationProtector $repo @('hunter2-value')
    foreach ($case in @(
            @('login with hunter2-value now', 'login with *** now'), @('password=abc123 next', 'password=*** next'), @('"access_token": "abc", "x": 1', '"access_token": ***, "x": 1'),
            @('Authorization: Bearer abc.def', 'Authorization: ***'), @('Cookie: a=b; c=d', 'Cookie: ***'), @('https://user:pw@example.com/x', 'https://***@example.com/x'),
            @(('gh' + 'p_' + 'a1' * 18), '***'), @('mail someone@example.com', 'mail ***@***'), @("$begin`nMIIEabcd`n$end`nafter", "***`n`nafter"),
            @("$repo\tools\test.ps1:12 failed", 'tools\test.ps1:12 failed'), @('s:/some folder/project-x/src/a.cpp:3', 'src/a.cpp:3'), @('/mnt/s/Some Folder/project-x/a', 'a'),
            @('S:\\Some Folder\\project-x\\a', 'a'), @("in $repo", 'in .'), @('S:\Some Folder\project-x-2\a', 'S:\Some Folder\project-x-2\a'),
            @("/home/$name/x", '/home/%USERNAME%/x'), @((Join-Path ([Environment]::GetFolderPath('UserProfile')) 'x'), '%USERPROFILE%\x'),
            @('sha256 9e458da0e30e2dd06a206af0f345d98a872bf7c1ce69eba31d44e139488e4ab8', 'sha256 9e458da0e30e2dd06a206af0f345d98a872bf7c1ce69eba31d44e139488e4ab8'),
            @('src/a.cpp:12:5: error: expected token before x', 'src/a.cpp:12:5: error: expected token before x'), @('wrangler@4.12.0 exit code 0xC0000005', 'wrangler@4.12.0 exit code 0xC0000005'))) {
        $got = Protect-ValidationText $case[0] $protector
        Check ($got -ceq $case[1]) "sanitising case $($script:checks): $(if ($got.Contains('*')) { $got } else { 'something was left or lost' })"
    }
    $watch = [Diagnostics.Stopwatch]::StartNew()
    foreach ($long in ('x' * 20KB), ('ab-' * 7KB), ('a.b' * 7KB)) { $null = Protect-ValidationText $long $protector }
    Check ($watch.Elapsed.TotalSeconds -lt 5) "one very long word costs no more than its length ($([int]$watch.Elapsed.TotalSeconds)s)"
    $pieces = @(@("x`n$begin`nMIIEabcdef", "MIIEabcdef`nabcd==", "$end`nplain") | ForEach-Object { Protect-ValidationText $_ $protector }) -join '|'
    Check ($pieces -notmatch 'MIIE|abcd' -and $pieces.EndsWith('plain')) 'a private key written in pieces stays out'
    $mention = Protect-ValidationText "$begin`nPASS: the marker is refused`nnext line" $protector
    Check ($mention.Contains('PASS: the marker is refused') -and (Protect-ValidationText 'later' $protector) -eq 'later') 'a mention of a key hides nothing after it'

    # --- what failed
    $found = @(Get-ValidationFailures @('[ok] an error: that is expected', 'PASS error: quoted', 'FAILED: 2 of 9 checks', 'ld.lld: error: undefined symbol: aln_x', '>>> referenced by b.c', 'FAIL line 12: a == b', 'FAIL line 12: a == b', 'TIMEOUT: stopped after 3 s'))
    Check ($found.Count -eq 4 -and $found[0].Text -eq 'FAIL line 12: a == b' -and $found[0].Count -eq 2 -and $found[1].Context[0] -eq '>>> referenced by b.c' -and $found[3].Text -like 'FAILED: 2 of*') 'assertions first, repeats counted, closing counts last, passed checks never'
    $legacy = @(Get-ValidationFailures @('seat table is broken', 'At S:\x\a.ps1:12 char:3', '+ throw "x"', '    + CategoryInfo : x'))
    Check ($legacy.Count -eq 1 -and $legacy[0].Text -eq 'seat table is broken (S:\x\a.ps1:12 char:3)') 'an error of Windows PowerShell keeps its message'
    $core = @(Get-ValidationFailures @('Exception: S:\x\a.ps1:3', 'Line |', '   3 |  throw "x"', '     |  ~~~~~~~~~', '     | seat table is broken'))
    Check ($core.Count -eq 1 -and $core[0].Text -eq 'seat table is broken (S:\x\a.ps1:3)') "and one of PowerShell 7 too: $($core[0].Text)"

    $facts = Get-ValidationGitFacts $root
    Check ($facts.Commit -match '^[0-9a-f]{12}$' -and $facts.Modified -is [bool]) 'the commit and whether the tree has changes'

    # --- interpreters
    $five = New-PowerShellInfo 'C:\Windows\powershell.exe' '5.1.26100.1' 'Desktop'
    $seven = New-PowerShellInfo 'C:\Program Files\WindowsApps\PowerShell_7.7.1_x64\pwsh.exe' '7.7.1' 'Core'
    $installed = @{ 'C:\Windows\powershell.exe' = $five; 'C:\Apps\WindowsApps\pwsh.exe' = $seven; 'C:\Apps\WindowsApps\PowerShell\pwsh.exe' = $seven; 'C:\old\pwsh.exe' = (New-PowerShellInfo 'C:\old\pwsh.exe' '6.2.0' 'Core'); 'C:\broken\pwsh.exe' = $null }
    $script:probed = @()
    $probe = { param($Path) $script:probed += $Path; $installed[$Path] }
    $places = { param($Edition) if ($Edition -eq 'Core') { 'C:\broken\pwsh.exe', 'C:\old\pwsh.exe', 'C:\Apps\WindowsApps\pwsh.exe', 'C:\Apps\WindowsApps\PowerShell\pwsh.exe' } else { 'C:\Windows\powershell.exe' } }
    $set = Find-PowerShells $five $places $probe
    Check ((@($set.All | ForEach-Object { $_.Label }) -join '|') -eq 'Windows PowerShell 5.1|PowerShell 7.7.1' -and $set.Current -eq $five -and $script:probed.Count -eq 3 -and -not $set.Rejected.Count) 'Windows PowerShell finds one PowerShell 7 behind two aliases, past a broken and an old one'
    $script:probed = @()
    $set = Find-PowerShells $seven $places $probe
    Check ((@($set.All | ForEach-Object { $_.Label }) -join '|') -eq 'Windows PowerShell 5.1|PowerShell 7.7.1' -and $set.Current -eq $seven -and ($script:probed -join '|') -eq 'C:\Windows\powershell.exe') 'PowerShell 7 finds Windows PowerShell and never takes its own alias for another one'
    $set = Find-PowerShells $installed['C:\old\pwsh.exe'] $places $probe
    Check ($set.All.Count -eq 2 -and $set.Current.Major -eq 6 -and $set.Core -eq $seven) 'an old PowerShell as the host still finds both'
    $set = Find-PowerShells $five { } $probe
    Check ($set.All.Count -eq 1 -and -not $set.Core -and ($set.Missing -join '|') -eq 'PowerShell 7' -and -not $set.Rejected.Count) 'without PowerShell 7 it is missing, not replaced'
    $set = Find-PowerShells $five { 'C:\broken\pwsh.exe', 'C:\old\pwsh.exe' } $probe
    Check ($set.All.Count -eq 1 -and ($set.Missing -join '|') -eq 'PowerShell 7' -and ($set.Rejected -join '|') -eq 'PowerShell 7') 'one that was found but does not work is said to be so'
    $set = Find-PowerShells $seven { 'C:\Apps\WindowsApps\pwsh.exe' } $probe
    Check ($set.All.Count -eq 1 -and -not $set.Desktop -and ($set.Missing -join '|') -eq 'Windows PowerShell 5.1') 'a second path of PowerShell 7 is never Windows PowerShell'
    Check ($null -eq (New-PowerShellInfo 'x' 'text' 'Core') -and $null -eq (New-PowerShellInfo 'x' '7.1' '') -and (New-PowerShellInfo 'x' '7.8.0-preview.1' 'Core').Label -eq 'PowerShell 7.8.0-preview.1') 'version and edition are read or refused'
    Check ($null -eq (New-PowerShellInfo 'x' '7.7.1' 'Desktop') -and $null -eq (New-PowerShellInfo 'x' '5.1.26100.1' 'Core') -and $null -eq (New-PowerShellInfo 'x' '2.0' 'Desktop')) 'an edition that cannot have the version is refused'
    Check ($five.HistoryLabel -eq ' (Windows PowerShell 5.1)' -and $seven.HistoryLabel -eq ' (PowerShell 7)' -and (New-PowerShellInfo 'x' '7.8.0' 'Core').HistoryLabel -eq $seven.HistoryLabel) 'the history of each interpreter is its own and survives an update'
    Check (@(Get-PowerShellCandidates 'Desktop' $false).Count -eq 0 -and (Select-PowerShells $seven -Windows $false).Missing.Count -eq 0 -and (Select-PowerShells $five -Windows $false).Missing.Count -eq 1) 'Linux neither looks for Windows PowerShell nor misses it'

    # Real programs: the installed interpreters, and small ones that answer wrongly or never.
    $real = Find-PowerShells
    Check ($real.Current.Version -eq "$($PSVersionTable.PSVersion)" -and $real.Current.Edition -eq $PSVersionTable.PSEdition -and $real.Current.Home -eq $PSHOME) 'the current interpreter is the one of this process'
    $hosted = Get-CurrentPowerShell 'C:\Editor\Editor Host.exe'
    Check ((Split-Path $hosted.Path) -eq $PSHOME -and (Test-Path -LiteralPath $hosted.Path) -and $hosted.Version -eq $real.Current.Version) 'inside the program of an editor it is the interpreter of the same installation'
    $programs = Join-Path $work ('programs ' + $accents)
    New-Item -ItemType Directory -Path $programs | Out-Null
    $write = { param($Name, $Text) $path = Join-Path $programs $Name; [IO.File]::WriteAllText($path, "@echo off`r`n$Text`r`n"); $path }
    $other = & $write 'other path.cmd' ('"{0}" %*' -f $real.Current.Path)
    $answer = Get-PowerShellInfo $other
    Check ($answer -and $answer.Path -eq $other -and $answer.Executable -eq $real.Current.Executable -and $answer.Label -eq $real.Current.Label -and $answer.Home -eq $PSHOME) 'another path with spaces and other letters is the same interpreter, with its real program'
    Check ((Select-PowerShells $real.Current @($answer)).All.Count -eq 1) 'and counts once'
    $lies = & $write 'edition.cmd' "echo 7.7.1`r`necho Desktop`r`necho C:\x`r`necho C:\x\pwsh.exe`r`necho AMD64"
    $mute = & $write 'mute.cmd' 'echo not a version'
    $fails = & $write 'fails.cmd' 'exit /b 3'
    $text = Join-Path $programs 'text.exe'
    [IO.File]::WriteAllText($text, 'not a program')
    Check (@($lies, $mute, $fails, $text, (Join-Path $programs 'none.exe') | Where-Object { Get-PowerShellInfo $_ }).Count -eq 0) 'a program that lies, says nothing useful, fails or cannot start is no interpreter'
    $slow = & $write 'slow.cmd' ":again`r`ngoto again"
    $watch = [Diagnostics.Stopwatch]::StartNew()
    $answer = Get-PowerShellInfo $slow 700
    $left = @(Get-CimInstance Win32_Process -Filter "Name='cmd.exe' AND ParentProcessId=$PID" | Where-Object { "$($_.CommandLine)".Contains('slow.cmd') })
    Check ($null -eq $answer -and $watch.Elapsed.TotalSeconds -lt 10 -and $left.Count -eq 0) 'one that never answers is stopped in time and leaves nothing running'
    $aliases = @(Get-PowerShellCandidates 'Core')
    $answers = @($aliases | ForEach-Object { Get-PowerShellInfo $_ })
    if ($aliases.Count) { Check ($answers.Count -eq $aliases.Count -and @($answers | Where-Object { $_.Edition -ne 'Core' }).Count -eq 0 -and (Select-PowerShells $answers[0] $answers).All.Count -eq 1) "every installed pwsh, aliases included, answers and counts once ($($aliases.Count) paths)" }
    else { Write-Host 'skipped: PowerShell 7 is not installed, so its real aliases were not checked' }

    # What a count says of a suite that ended with 0.
    Check ((Get-ValidationChecks @('3 checks', 'more', 'all: 12 checks, 0 failures')) -eq 12 -and (Get-ValidationChecks @('0 checks')) -eq 0 -and (Get-ValidationChecks @('passed', 'checks: many')) -eq -1 -and (Get-ValidationChecks @()) -eq -1) 'the last count is the one of the suite'
    foreach ($case in @(@('exe', 5, 0, '', ''), @('exe', 5, 5, '', ''), @('exe', 4, 5, '', 'FAIL'), @('exe', -1, 0, '', 'FAIL'), @('exe', 0, 0, '', 'FAIL'), @('hle', -1, 1, '', 'FAIL'), @('linux', -1, 1, '', 'FAIL'), @('linux', 0, 0, 'skipped: no game', 'NOT RUN'),
            @('exe', 0, 3, 'skipped: no game', 'FAIL'), @('exe', 2, 3, 'skipped: no game', 'FAIL'), @('exe', 2, 0, 'skipped: no game', ''), @('script', -1, 0, '', ''), @('python', -1, 0, '', ''), @('node', -1, 3, '', 'FAIL'), @('node', -1, 0, '', ''))) {
        $found = Get-ValidationCheckProblem $case[0] $case[1] $case[2] @('a line', $case[3])
        Check ("$(if ($found) { $found.Status })" -ceq $case[4]) "$($case[0]) with $($case[1]) checks of $($case[2]) and '$($case[3])' is '$($case[4])', not '$(if ($found) { $found.Status })'"
    }

    # A build no line names was not read, whatever the count says.
    $three = 'CUSA00062-1.06', 'CUSA00062-1.00', 'CUSA04430-1.00'
    $named = @($three | ForEach-Object { "GAME BUILD $_ read" })
    foreach ($case in @(@($named, $three, ''), @(@('9 checks', $named[0], $named[2]), $three, $three[1]), @(@($named[0], $named[1], "  SKIPPED $($three[2]): no prepared stream.dat"), $three, $three[2]),
            @(@("GAME BUILD $($three[0]) read twice", "the GAME BUILD $($three[0]) read"), $three[0], $three[0]), @(@('9 checks'), $three, ($three -join ',')), @(@('9 checks'), @(), ''), @(@(), $three[0], $three[0]))) {
        $unread = @(Get-ValidationUnreadBuilds $case[0] $case[1]) -join ','
        Check ($unread -ceq $case[2]) "of '$($case[1] -join ',')' the builds never read are '$($case[2])', not '$unread'"
    }
    Check (@(Get-ValidationUnreadBuilds @('9 checks') $null).Count -eq 0) 'a suite without builds needs none'

    $suites = @((New-ValidationSuite 1 's' 'a (Windows PowerShell 5.1)' 'a (Windows PowerShell 5.1)' 'a' $five), (New-ValidationSuite 2 's' 'a (PowerShell 7.7.1)' 'a (PowerShell 7.7.1)' 'a7' $seven), (New-ValidationSuite 3 's' 'b' 'b'))
    Start-Validation $work $reports ([ordered]@{ Project = 'Test'; Version = '1' }) (New-ValidationSelection '' 0 3 3) $suites
    Complete-TestSuite $suites[0] 'PASS' @('4 checks') 0 4
    $null = Complete-Validation -Interrupted
    $json = Get-RunText $script:Validation.Name 'summary.json' | ConvertFrom-Json
    Check ($json.suites[0].id -eq 'a' -and $json.suites[0].interpreter.edition -eq 'Desktop' -and $json.suites[0].interpreter.version -eq '5.1.26100.1' -and $json.suites[1].status -eq 'NOT RUN' -and $null -eq $json.suites[2].interpreter) 'summary.json has the interpreter of each PowerShell suite'
    $summary = Get-RunText $script:Validation.Name 'summary.txt'
    Check ($summary -match '001 a \(Windows PowerShell 5\.1\) \| PASS \| \S+ \| exit code 0 \| 4 checks' -and -not $summary.Contains('PowerShell 7.7.1 |')) "only interpreters that ran are listed as such: $summary"
    $tag = " ($($real.Current.Label))"
    $slug = $real.Current.Label.ToLowerInvariant() -replace ' ', '-'

    # --- the removal of a run's temporary folders, with an injected clock
    $state = @{}
    $pause = { $state.ms += 200; $state.pauses++; if ($state.held -and $state.pauses -ge $state.releaseAfter) { $state.held.Dispose(); $state.held = $null } }
    $elapsed = { $state.ms / 1000 }
    function New-CleanupCase([int]$ReleaseAfter = 0) {
        $folder = New-TestTempDirectory 'aln-cleanup' $root
        $file = Join-Path $folder.Path 'out.txt'
        [IO.File]::WriteAllText($file, 'x')
        $state.ms = 0; $state.pauses = 0; $state.releaseAfter = $ReleaseAfter
        $state.held = if ($ReleaseAfter) { [IO.File]::Open($file, 'Open', 'Read', 'None') } else { $null }
        return $folder
    }

    $case = New-CleanupCase
    Check-Equal 'a folder nothing holds: reason' '' (Remove-RunFolder $case -Elapsed $elapsed -Pause $pause)
    Check-Equal 'a folder nothing holds: pauses' 0 $state.pauses
    Check-Equal 'a folder nothing holds: still there' $false (Test-Path -LiteralPath $case.Path)
    Check-Equal 'a folder already removed: reason' '' (Remove-RunFolder $case -Remove { throw 'called' } -Elapsed $elapsed -Pause $pause)

    foreach ($releaseAfter in 20, 74) {
        $case = New-CleanupCase $releaseAfter
        Check-Equal "a file released after $releaseAfter pauses: reason" '' (Remove-RunFolder $case -Elapsed $elapsed -Pause $pause)
        Check-Equal "a file released after $releaseAfter pauses: pauses" $releaseAfter $state.pauses
        Check-Equal "a file released after $releaseAfter pauses: folder still there" $false (Test-Path -LiteralPath $case.Path)
    }

    $case = New-CleanupCase 1000
    try {
        $why = Remove-RunFolder $case -Elapsed $elapsed -Pause $pause
        Check-Equal 'a file never released: the reason names it' $true ($why.Contains('out.txt')) $why
        Check-Equal 'a file never released: seconds before giving up' 15 ($state.ms / 1000)
        Check-Equal 'a file never released: folder still there' $true (Test-Path -LiteralPath $case.Path)
    } finally { if ($state.held) { $state.held.Dispose(); $state.held = $null } }
    Check-Equal 'the same folder once released: reason' '' (Remove-RunFolder $case)

    # --- tools\test.ps1 on a copied tree, in a folder with spaces and other letters
    $tree = Join-Path $work ('tree ' + $accents)
    $temp = Join-Path $work 'temp'
    $marks = Join-Path $work 'marks'
    $bin = Join-Path $work 'bin'
    New-Item -ItemType Directory -Path (Join-Path $tree 'tools'), (Join-Path $tree 'tests\support'), (Join-Path $tree 'build\cmake\clang64'), $temp, $marks, $bin | Out-Null
    Copy-Item -Path (Join-Path $root 'tools\*.ps1'), (Join-Path $root 'tools\*.json'), (Join-Path $root 'tools\tree_snapshot.py') -Destination (Join-Path $tree 'tools')
    Copy-Item -LiteralPath (Join-Path $root 'tests\support\test_temp_dir.ps1') -Destination (Join-Path $tree 'tests\support')
    [IO.File]::WriteAllText((Join-Path $tree 'CMakeLists.txt'), "project(alienation_pc VERSION 9.9.9 LANGUAGES C)`n")
    [IO.File]::WriteAllText((Join-Path $tree '.gitignore'), "/build/`n")
    [IO.File]::WriteAllText((Join-Path $tree 'build\cmake\clang64\build.ninja'), "# stand-in`n")

    $scripts = @{
        'pass_tests.ps1' = "[Console]::OutputEncoding = New-Object Text.UTF8Encoding(`$false)`n'arguments: ' + (`$args -join '|')`n'letters: a' + [char]0x00e7 + [char]0x65e5`n[Console]::Error.WriteLine('to stderr')`n'skipped: rsync is not installed'`n'7 checks passed'"
        'flood_tests.ps1' = "`$block = ('x' * 90 + [Environment]::NewLine) * 1000`nforeach (`$i in 1..5) { [Console]::Out.Write(`$block); [Console]::Error.Write(`$block) }`n'last line'"
        'fail_tests.ps1' = "'FAIL: seats stay assigned'`n'  expected: 2'`n'3 checks, 1 failed'`nexit 3"
        'slow_tests.ps1' = "'work started'`nif (`$env:TEST_BASH) { & `$env:TEST_BASH --norc --noprofile -c '/usr/bin/sleep 90 & read -r p < /proc/`$!/winpid; echo `$p > `$MARKS/orphan.pid' }`n[IO.File]::WriteAllText((Join-Path `$env:MARKS 'slow.pid'), `"`$PID`")`nStart-Sleep 60"
        'touch_tests.ps1' = "[IO.File]::WriteAllText((Join-Path (Split-Path `$PSScriptRoot) 'left.txt'), 'x')"
        'shell_tests.ps1' = "'edition ' + `$PSVersionTable.PSEdition + ' ' + `$PSVersionTable.PSVersion`n'hash ' + (Get-FileHash -LiteralPath `$PSCommandPath).Hash.Length`nif (`$PSVersionTable.PSEdition -eq 'Desktop') { 'skipped: long names (PowerShell 7 required)' } elseif (`$env:TEST_CORE_FAILS) { exit 1 }"
        'nested_tests.ps1' = "'reports of a nested run: ' + (`$env:ALN_VALIDATION_ROOT -like `"`$env:TEMP*`")"
        # Ends with 0 and leaves a hidden program that holds a file until HOLD_SECONDS pass or held.release appears.
        'held_tests.ps1' = @'
$code = '$f = [IO.File]::Open((Join-Path $env:TEMP ''held.txt''), ''Create'', ''Write'', ''None''); [IO.File]::WriteAllText((Join-Path $env:MARKS ''held.ready''), [string]$PID); $until = [DateTime]::UtcNow.AddSeconds([int]$env:HOLD_SECONDS); while ([DateTime]::UtcNow -lt $until -and -not (Test-Path -LiteralPath (Join-Path $env:MARKS ''held.release''))) { Start-Sleep -Milliseconds 100 }; [IO.File]::WriteAllText((Join-Path $env:MARKS ''held.freed''), ''x''); $f.Dispose()'
$null = Start-Process -FilePath (Get-Process -Id $PID).Path -ArgumentList '-NoProfile', '-Command', $code -WindowStyle Hidden
$watch = [Diagnostics.Stopwatch]::StartNew()
while (-not (Test-Path -LiteralPath (Join-Path $env:MARKS 'held.ready')) -and $watch.Elapsed.TotalSeconds -lt 20) { Start-Sleep -Milliseconds 100 }
if (Test-Path -LiteralPath (Join-Path $env:MARKS 'held.ready')) { '1 checks passed' } else { exit 1 }
'@
    }
    foreach ($name in $scripts.Keys) { [IO.File]::WriteAllText((Join-Path $tree "tests\$name"), $scripts[$name] + "`n") }
    [IO.File]::WriteAllText((Join-Path $bin 'ninja.cmd'), "@echo off`r`necho %* | findstr /c:`" -n `" >nul && (echo [1/1] Linking aln-made-tests.exe& exit /b 0)`r`necho %* | findstr /c:`"aln-made-tests`" >nul || exit /b 0`r`necho [1/2] Building made.obj`r`necho src/made.cpp:12:5: error: unknown type name 'seat'`r`nexit /b 1`r`n")
    [IO.File]::AppendAllText((Join-Path $tree 'tools\_common.ps1'), "`nfunction Get-ToolchainStatus { @{ Ready = `$true; Bin = '$bin' } }`n")

    $discovery = Read-Text (Join-Path $root 'tools\_powershell.ps1')
    $start = '$process = [System.Diagnostics.Process]::Start($info)'
    Check ($discovery.Contains($start)) 'the start of an identification is found'
    [IO.File]::WriteAllText((Join-Path $tree 'tools\_powershell.ps1'), $discovery.Replace($start, '[IO.File]::AppendAllText((Join-Path $env:MARKS "probes.txt"), "$Path`n"); ' + $start))

    $cleanupSource = Read-Text (Join-Path $root 'tools\_validation.ps1')
    $limit = '[double]$LimitSeconds = 15'
    Check ($cleanupSource.Contains($limit)) 'the cleanup limit is found'
    [IO.File]::WriteAllText((Join-Path $tree 'tools\_validation.ps1'), $cleanupSource.Replace($limit, '[double]$LimitSeconds = $(if ($env:TEST_CLEANUP_LIMIT) { $env:TEST_CLEANUP_LIMIT } else { 15 })'), (New-Object Text.UTF8Encoding($true)))

    $table = @(
        '$s = ''Synthetic'''
        'Add-Suite $s ''script'' ''tests\pass_tests.ps1'' ''green'' @{ Host = $hostShell; Args = @(''one two'', ''x&y''); Title = ''first pass'' }'
        'Add-Suite $s ''script'' ''tests\pass_tests.ps1'' ''green'' @{ Host = $hostShell; Args = @(''again''); Label = '' (again)'' }'
        'Add-Suite $s ''script'' ''tests\nested_tests.ps1'' ''green'' @{ Host = $hostShell }'
        'Add-Suite $s ''script'' ''tests\flood_tests.ps1'' ''mixed'' @{ Host = $hostShell }'
        'Add-Suite $s ''script'' ''tests\fail_tests.ps1'' ''mixed'' @{ Host = $hostShell }'
        'Add-Suite $s ''script'' ''tests\slow_tests.ps1'' ''mixed'' @{ Host = $hostShell; Timeout = 2 }'
        'Add-Suite $s ''python'' ''tests\needs_tests.py'' ''mixed'''
        'Add-Suite $s ''exe'' ''aln-made-tests'' ''compiled'''
        'Add-Suite $s ''script'' ''tests\touch_tests.ps1'' ''changes'' @{ Host = $hostShell }'
        'Add-Suite $s ''script'' ''tests\nested_tests.ps1'' ''changes'' @{ Host = $hostShell; Label = '' (after)'' }'
        'Add-Suite $s ''script'' ''tests\slow_tests.ps1'' ''stopped'' @{ Host = $hostShell }'
        'Add-NotRun $s ''optional part'' ''its tool is not installed'''
        'Add-ShellSuites $s ''tests\shell_tests.ps1'' ''shells'' ''interpreters: '''
        'Add-Suite $s ''script'' ''tests\held_tests.ps1'' ''held'' @{ Host = $hostShell }'
        '')
    $runner = Read-Text (Join-Path $root 'tools\test.ps1')
    $from = $runner.IndexOf('$s = ''Build and parity''')
    $to = $runner.IndexOf('# Test targets the CMake generator')
    Check ($from -gt 0 -and $to -gt $from) 'the suite table of test.ps1 is found'
    $gate = Join-Path $tree 'tools\test.ps1'
    [IO.File]::WriteAllText($gate, $runner.Substring(0, $from) + ($table -join "`n") + $runner.Substring($to), (New-Object Text.UTF8Encoding($true)))
    $short = ($table[0], $table[1], $table[2], $table[12], '$shells = Select-PowerShells $shells.Current', $table[13], 'Add-MissingShells $s ''shell tests''', '') -join "`n"
    [IO.File]::WriteAllText((Join-Path $tree 'tools\full.ps1'), $runner.Substring(0, $from) + $short + $runner.Substring($to), (New-Object Text.UTF8Encoding($true)))

    $bash = $null
    $git = Get-Command git.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    foreach ($up in 2, 3) {
        $folder = $git.Source
        foreach ($i in 1..$up) { if ($folder) { $folder = Split-Path $folder } }
        if (-not $bash -and $folder -and (Test-Path -LiteralPath (Join-Path $folder 'usr\bin\bash.exe'))) { $bash = Join-Path $folder 'usr\bin\bash.exe' }
    }
    if (-not $bash) { Write-Host 'skipped: Git for Windows bash is not installed, so programs without a living parent were not checked' }

    $logs = Join-Path $tree 'build\logs\validation'
    $repository = Join-Path $work 'tree.git'
    $settings = @{ GIT_DIR = $repository; GIT_WORK_TREE = $tree; TEMP = $temp; TMP = $temp; MARKS = $marks; ALN_VALIDATION_ROOT = $null; ALN_TEST_ANIMATE = $null; TEST_BASH = $bash
                   ALN_TEST_HISTORY = $null; ALN_TEST_PACKAGES = $null; ALN_TEST_DLC_PACKAGES = $null; ALN_FAKE_PASSWORD = 'correct-horse'; TEST_CORE_FAILS = $null; HOLD_SECONDS = '4'; TEST_CLEANUP_LIMIT = $null }
    $before = @{}
    foreach ($name in $settings.Keys) { $before[$name] = [Environment]::GetEnvironmentVariable($name) }

    function Invoke-Runner([string[]]$Arguments, [hashtable]$More = @{}, [string]$Script = $gate, [string]$From = $root, [string]$With = $shell) {
        foreach ($name in $More.Keys) { [Environment]::SetEnvironmentVariable($name, $More[$name]) }
        $preference = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        $encoding = [Console]::OutputEncoding
        $modules = $env:PSModulePath
        if ($PSVersionTable.PSEdition -eq 'Core' -and [IO.Path]::GetFileNameWithoutExtension($With) -eq 'powershell') { $env:PSModulePath = $null }
        Push-Location -LiteralPath $From
        try { [Console]::OutputEncoding = $utf8; $text = & $With -NoProfile -ExecutionPolicy Bypass -File $Script @Arguments 2>&1 | Out-String; $code = $LASTEXITCODE }
        finally { Pop-Location; $env:PSModulePath = $modules; [Console]::OutputEncoding = $encoding; $ErrorActionPreference = $preference; foreach ($name in $More.Keys) { [Environment]::SetEnvironmentVariable($name, $settings[$name]) } }
        $lines = @($text -split "\r?\n" | Where-Object { $_ -and $_ -notmatch '^\d+% \|' })
        return [pscustomobject]@{ Code = $code; Text = $text; Lines = $lines }
    }
    function Get-TreeRun([string]$Name) {
        $folder = Join-Path $logs $Name
        return [pscustomobject]@{ Log = (Read-Text (Join-Path $folder 'validation.log')); Json = (Read-Text (Join-Path $folder 'summary.json') | ConvertFrom-Json)
                                  Suites = @(Get-ChildItem -LiteralPath (Join-Path $folder 'suites') | ForEach-Object { $_.Name }); Folder = $folder }
    }
    function Test-SlowEnded {
        $ids = @(Get-ChildItem -LiteralPath $marks -Filter '*.pid' | ForEach-Object { [int](Read-Text $_.FullName) })
        return $ids.Count -eq $(if ($bash) { 2 } else { 1 }) -and -not (Get-Process -Id $ids -ErrorAction SilentlyContinue)
    }
    function Get-RunNames { return @(Get-ChildItem -LiteralPath $logs -Directory -ErrorAction SilentlyContinue | ForEach-Object { $_.Name }) -join ' ' }

    function Get-TempFolders { return @(Get-ChildItem -LiteralPath $temp -Directory -Filter 'aln-*' | ForEach-Object { $_.Name }) }
    function Check-Outcome([string]$Case, $Run, [int]$Code, [string]$Result, [string[]]$Before, [int]$Kept) {
        $summary = (Get-TreeRun ($Run.Lines[-1] -replace '^.*(run_\d+).*$', '$1')).Json
        Check-Equal "${Case}: exit code" $Code $Run.Code $Run.Text
        Check-Equal "${Case}: result in summary.json" $Result $summary.result
        Check-Equal "${Case}: exit code in summary.json" $Run.Code $summary.exitCode
        $new = @(Get-TempFolders | Where-Object { $Before -notcontains $_ })
        Check-Equal "${Case}: temporary folders left" $Kept $new.Count ($new -join ' ')
    }
    try {
        & git init --bare --quiet $repository
        & git config --file (Join-Path $repository 'config') core.bare false
        foreach ($name in $settings.Keys) { [Environment]::SetEnvironmentVariable($name, $settings[$name]) }

        $run = Invoke-Runner @('-List')
        Check ($run.Code -eq 0 -and $run.Text.Contains("$(12 + $real.All.Count) suites") -and -not (Test-Path -LiteralPath $logs)) '-List writes no report'

        # Passing, filtered, redirected: three lines, everything else in the log.
        $run = Invoke-Runner @('-Filter', 'green', '-NoBuild') -From $temp
        Check ($run.Code -eq 0 -and $run.Lines.Count -eq 3) "a passing run prints three lines: $($run.Text)"
        Check ($run.Lines[0] -match '^PASS  3/3 suites \| 14 checks \| \d+s \| partial$' -and $run.Lines[1] -eq 'Skipped parts  2' -and $run.Lines[2] -ceq "Log: $logs\run_001\validation.log" -and (Test-Path -LiteralPath $run.Lines[2].Substring(5))) "result, skipped parts and log: $($run.Lines -join ' / ')"
        $one = Get-TreeRun 'run_001'
        Check ($one.Log.Contains('arguments: one two|x&y') -and $one.Log.Contains('letters: a' + [char]0x00e7 + [char]0x65e5) -and $one.Log.Contains('to stderr')) 'arguments with spaces, other letters and stderr are in the log'
        Check (($one.Suites -join ' ') -eq "001-first-pass-$slug.log 002-pass-again-$slug.log 003-nested-$slug.log" -and $one.Json.suites[0].name -eq "tests\pass_tests.ps1$tag" -and $one.Json.suites[0].title -eq "first pass$tag") "each suite has its log and both names: $($one.Suites -join ' ')"
        Check ($one.Log.Contains('9.9.9') -and $one.Log.Contains('.\tools\test.ps1 -Filter green -NoBuild') -and $one.Log.Contains('Slowest suites') -and $one.Log -match 'STAGE Preparing[\s\S]+STAGE Running[\s\S]+STAGE Reporting') 'the log names the version, the command, the stages and the timing'
        Check ($one.Log.Contains('reports of a nested run: True')) 'a run started by a suite cannot reach these reports'
        Check ($one.Json.totals.checks -eq 14 -and $one.Json.totals.notRun -eq 0 -and $one.Json.result -eq 'PASS') 'checks are counted once'

        # -Detail and -Verbose print the output, and the second equal run is compared with the first.
        $run = Invoke-Runner @('-Filter', 'nested_tests.ps1 green', '-NoBuild', '-Detail')
        Check ($run.Code -eq 0 -and $run.Text.Contains('reports of a nested run') -and $run.Text -match 'PASS\s+tests\\nested_tests\.ps1') '-Detail shows the output and the suites'
        $run = Invoke-Runner @('-Filter', 'nested_tests.ps1 green', '-NoBuild', '-Verbose')
        Check ($run.Code -eq 0 -and $run.Text.Contains('reports of a nested run') -and $run.Text -notmatch 'VERBOSE:') '-Verbose does the same'
        Check ((Get-TreeRun 'run_003').Log.Contains('Previous comparable run:') -and (Get-TreeRun 'run_001').Log -eq $one.Log) 'runs are compared and earlier logs stay as they were'

        # A terminal: one area redrawn in place and gone before the result; the log has none of it.
        $run = Invoke-Runner @('-Filter', 'nested_tests.ps1 green', '-NoBuild') @{ ALN_TEST_ANIMATE = '1' }
        $area = $run.Text.LastIndexOf("$escape[0J")
        Check ($run.Code -eq 0 -and $run.Text.Contains('0/1 | PASS 0 | FAIL 0') -and $run.Text.Contains('Preparing') -and $area -gt 0 -and $run.Text.Substring($area) -match 'PASS  1/1 suites') 'a terminal gets the area, then the result'
        Check ($run.Text -notmatch '100%' -and (Get-TreeRun 'run_004').Log -notmatch '\x1b|\d+% [|/\\-]') 'never 100% before the end, and no drawing in the log'

        # Failure, timeout, missing dependency and a flood on both streams.
        $folders = Get-TempFolders
        $run = Invoke-Runner @('-Filter', 'mixed', '-NoBuild')
        Check-Outcome 'a failed suite' $run 1 'FAIL' $folders 0
        $mixed = Get-TreeRun 'run_005'
        Check ($run.Code -eq 1 -and $run.Lines[0] -match '^FAIL  1/4 suites \| 3 failures \| ' -and $run.Lines -contains "Failed  fail_tests.ps1$tag" -and $run.Lines -contains 'Reason  seats stay assigned') "a failing run is short: $($run.Text)"
        Check ($run.Lines[-1] -ceq "Log: $logs\run_005\validation.log" -and $run.Lines.Count -le 9) 'and ends with the log'
        $states = @($mixed.Json.suites | ForEach-Object { $_.status }) -join ' '
        Check ($states -eq 'PASS FAIL TIMEOUT FAIL' -and $mixed.Json.suites[1].exitCode -eq 3 -and $mixed.Json.suites[3].cause -eq 'missing dependency') "each state is its own: $states"
        Check ($mixed.Log.Contains('work started') -and $mixed.Log.Contains('TIMEOUT: stopped after 2 s') -and $mixed.Log.Contains('Missing dependencies')) 'a stopped suite keeps what it wrote'
        Check (([regex]::Matches((Read-Text (Join-Path $mixed.Folder "suites\001-flood-$slug.log")), '(?m)^x{90}\r?$')).Count -eq 10000 -and $mixed.Log.Contains('last line')) 'ten thousand lines on both streams arrive whole'
        Check (Test-SlowEnded) 'the program that timed out is gone, with what it left without a parent'

        # A failed build is reported once, with the place in the source.
        $run = Invoke-Runner @('-Filter', 'compiled')
        $built = Get-TreeRun 'run_006'
        Check ($run.Code -eq 1 -and $run.Lines[0] -match '^FAIL  0/1 suites \| 1 failure \| ' -and $run.Lines -contains 'Reason  src/made.cpp:12: unknown type name ''seat''' -and $run.Lines -contains 'Not built  1 suite') "a compile error has its file and line: $($run.Text)"
        Check ($built.Json.suites[0].status -eq 'NOT BUILT' -and $built.Json.totals.failures -eq 1 -and $built.Log.Contains('[1/2] Building made.obj')) 'the suite is not a second failure, and the log has the output of ninja'

        # Preparation that fails before the first suite.
        $stray = New-Item -ItemType Directory -Path (Join-Path $tree 'tests\stray')
        $run = Invoke-Runner @('-Filter', 'green', '-NoBuild')
        Remove-Item -LiteralPath $stray.FullName
        Check ($run.Code -eq 1 -and $run.Lines -contains 'Failed  preparation' -and (Get-TreeRun 'run_007').Log.Contains('empty directory: tests/stray') -and (Get-TreeRun 'run_007').Json.totals.notRun -eq 3) "a failed preparation is reported and nothing ran: $($run.Text)"

        # A suite that changes the working tree stops the run.
        $folders = Get-TempFolders
        $run = Invoke-Runner @('-Filter', 'changes', '-NoBuild')
        Check-Outcome 'a changed tree keeps its folder for diagnosis' $run 1 'FAIL' $folders 1
        $touched = Get-TreeRun 'run_008'
        Remove-Item -LiteralPath (Join-Path $tree 'left.txt')
        Check ($run.Code -eq 1 -and $touched.Json.suites[0].status -eq 'FAIL' -and $touched.Json.suites[1].status -eq 'NOT RUN' -and $touched.Log.Contains('added: left.txt')) "a changed working tree fails the suite that changed it: $($run.Text)"

        # The result does not depend on the reports.
        $names = Get-RunNames
        $run = Invoke-Runner @('-Filter', 'nested_tests.ps1 green', '-NoBuild') @{ ALN_VALIDATION_ROOT = (Join-Path $file 'reports') }
        Check ($run.Code -eq 0 -and $run.Lines[0].StartsWith('PASS  1/1') -and $run.Lines[1].StartsWith('Log incomplete') -and (Get-RunNames) -eq $names) "without a report folder the run still passes: $($run.Text)"

        $run = Invoke-Runner @('-Filter', 'nested_tests.ps1 green', '-NoBuild') @{ ALN_VALIDATION_ROOT = 'my reports' } -From $temp
        $outside = Join-Path $temp 'my reports\run_001'
        Check ($run.Code -eq 0 -and $run.Lines[-1] -ceq "Log: $outside\validation.log" -and (Read-Text (Join-Path $outside 'summary.txt')) -match '(?m)^Log\s+run_001\\validation\.log\r?$') "a relative report folder is shown whole and stays out of the reports: $($run.Text)"
        Check (-not (@('validation.log', 'summary.txt', 'summary.json' | ForEach-Object { Read-Text (Join-Path $outside $_) }) -join '').Contains($work)) 'reports outside the repository name no local folder'

        # Ctrl+C: stopping the pipeline is what the console does.
        Get-ChildItem -LiteralPath $marks | Remove-Item
        $other = Start-Process -FilePath $shell -ArgumentList '-NoProfile', '-Command', 'Start-Sleep 60' -WindowStyle Hidden -PassThru
        try {
            $owner = $env:ALN_RUN_OWNER
            $folders = Get-TempFolders
            $session = [powershell]::Create().AddScript('param($Gate) & $Gate -Filter stopped -NoBuild').AddArgument($gate)
            $wait = $session.BeginInvoke()
            $watch = [Diagnostics.Stopwatch]::StartNew()
            while (-not (Test-Path -LiteralPath (Join-Path $marks 'slow.pid')) -and -not $wait.IsCompleted -and $watch.Elapsed.TotalSeconds -lt 30) { Start-Sleep -Milliseconds 100 }
            Start-Sleep -Milliseconds 600
            $session.Stop()
            $said = @($session.Streams.Information | ForEach-Object { "$($_.MessageData)" })
            $session.Dispose()
            $stopped = Get-TreeRun 'run_009'
            Check ($stopped.Json.result -eq 'INTERRUPTED' -and $stopped.Json.exitCode -eq 1 -and $stopped.Json.suites[0].status -eq 'INTERRUPTED' -and $stopped.Json.totals.failures -eq 0) 'an interrupted run is neither a pass nor a failure'
            Check ($stopped.Log.Contains('work started') -and "$($said[0])".StartsWith('INTERRUPTED  0/1 suites') -and "$($said[-1])" -ceq "Log: $logs\run_009\validation.log") "it keeps the partial output and says where: $($said -join ' / ')"
            Check ((Test-SlowEnded) -and -not $other.HasExited) 'its own program is ended, another one is not'
            $left = @(Get-TempFolders | Where-Object { $folders -notcontains $_ })
            Check-Equal 'an interrupted run: temporary folders left' 0 $left.Count ($left -join ' ')
            Check-Equal 'an interrupted run: TEMP' $temp $env:TEMP
            Check-Equal 'an interrupted run: owner mark' $owner $env:ALN_RUN_OWNER
        } finally { if (-not $other.HasExited) { $other.Kill() }; $other.Dispose() }
        Check ((Read-Text (Join-Path $logs 'latest\summary.json')) -eq (Read-Text (Join-Path $logs 'run_009\summary.json'))) 'latest is the interrupted run, the last one that ended'

        $run = Invoke-Runner @('-NoBuild') -Script (Join-Path $tree 'tools\full.ps1')
        $full = Get-TreeRun 'run_010'
        Check ($run.Code -eq 0 -and $run.Lines[0] -match '^PASS  3/3 suites \| 14 checks \| \d+s$' -and $run.Lines -contains 'Not run  2 suites' -and $full.Log.Contains("shell tests under $(if ($real.Current.Edition -eq 'Core') { 'Windows PowerShell 5.1' } else { 'PowerShell 7' })") -and $full.Json.selection.kind -eq 'full' -and -not $full.Json.selection.partial -and
               $full.Log.Contains('every suite (3 of 3 suites)')) "a run without a filter is a full one: $($run.Text)"

        foreach ($held in @(
                @{ Case = 'a file released late'; More = @{}; Code = 0; Result = 'PASS'; Kept = 0; Freed = $true }
                @{ Case = 'a file held past the limit'; More = @{ HOLD_SECONDS = '60'; TEST_CLEANUP_LIMIT = '1' }; Code = 1; Result = 'FAIL'; Kept = 1; Freed = $false })) {
            Remove-Item -Path (Join-Path $marks 'held.*')
            $folders = Get-TempFolders
            try {
                $run = Invoke-Runner @('-Filter', 'held', '-NoBuild') $held.More
                Check-Equal "$($held.Case): released before the run ended" $held.Freed (Test-Path -LiteralPath (Join-Path $marks 'held.freed'))
                Check-Outcome $held.Case $run $held.Code $held.Result $folders $held.Kept
                $suite = (Get-TreeRun ($run.Lines[-1] -replace '^.*(run_\d+).*$', '$1')).Json.suites[0]
                Check-Equal "$($held.Case): suite status" 'PASS' $suite.status
                Check-Equal "$($held.Case): suite checks" 1 $suite.checks
            } finally {
                # The handle is taken before the release: Get-Process can still list a program that has already ended.
                $ready = Join-Path $marks 'held.ready'
                $holder = if (Test-Path -LiteralPath $ready) { Get-Process -Id ([int](Read-Text $ready)) -ErrorAction SilentlyContinue }
                if ($holder) { $null = $holder.Handle }
                [IO.File]::WriteAllText((Join-Path $marks 'held.release'), 'x')
                if ($holder) {
                    $watch = [Diagnostics.Stopwatch]::StartNew()
                    $ended = $holder.WaitForExit(30000)
                    Check-Equal "$($held.Case): holding program ended" $true $ended "after $([int]$watch.Elapsed.TotalSeconds) s; saw the release: $(Test-Path -LiteralPath (Join-Path $marks 'held.freed'))"
                    $holder.Dispose()
                }
            }
        }

        # Every interpreter as the host, PowerShell 7 through each of its paths: the same suites, each run by the one it names.
        $historyFile = Join-Path $tree 'build\test-history\timings.json'
        $old = New-TestHistory $historyFile
        $null = Add-SuiteSample $old 'tests\shell_tests.ps1' 'PASS' 500
        $null = Save-TestHistory $old
        $probes = Join-Path $marks 'probes.txt'
        $expected = @($real.All | ForEach-Object { "shell ($($_.Label))" }) -join '|'
        $hosts = @(@($shell; $real.All | ForEach-Object { $_.Path }; $aliases) | Select-Object -Unique)
        foreach ($with in $hosts) {
            Remove-Item -LiteralPath $probes -ErrorAction SilentlyContinue
            $run = Invoke-Runner @('-Filter', 'interpreters', '-NoBuild') -With $with
            $both = Get-TreeRun ($run.Lines[-1] -replace '^.*(run_\d+).*$', '$1')
            $listed = @($both.Json.suites)
            Check ($run.Code -eq 0 -and (@($listed | ForEach-Object { $_.title }) -join '|') -eq $expected -and $both.Json.totals.suites -eq $real.All.Count -and @($listed | Select-Object -ExpandProperty id -Unique).Count -eq $real.All.Count) "one suite for each interpreter under ${with}: $($run.Text)"
            for ($i = 0; $i -lt $listed.Count; $i++) {
                $shellInfo = $real.All[$i]
                $output = Read-Text (Join-Path $both.Folder $listed[$i].log)
                $said = $listed[$i].interpreter
                Check ($output.Contains("edition $($shellInfo.Edition) $($shellInfo.Version)") -and $output.Contains('hash 64') -and $said.edition -eq $shellInfo.Edition -and $said.version -eq $shellInfo.Version -and $output.Contains("interpreter: $($shellInfo.Label) | $($shellInfo.Version) $($shellInfo.Edition)")) "$($shellInfo.Label) is named, is the one that ran, and has its modules under $with"
            }
            $asked = @(if (Test-Path -LiteralPath $probes) { [IO.File]::ReadAllLines($probes) })
            Check ($asked.Count -eq $real.All.Count - 1) "the interpreters are identified once in a run, not for each suite ($($asked.Count))"
            if ($real.All.Count -eq 2) { Check ($both.Json.totals.skippedParts -eq 0) 'a part that PowerShell 7 ran is not reported as skipped' }
            if ($with -eq $hosts[0]) { Check ($both.Log -notmatch 'previous 8m') 'durations of an unknown interpreter are not used' }
        }
        $history = Read-HistoryFile $historyFile
        Check (@($real.All | Where-Object { -not $history.Suites.ContainsKey("tests\shell_tests.ps1$($_.HistoryLabel)") }).Count -eq 0 -and $history.Suites['tests\shell_tests.ps1'][0].seconds -eq 500) 'each interpreter has its own history, and the earlier one is kept'

        if ($real.All.Count -eq 2) {
            $run = Invoke-Runner @('-Filter', 'interpreters: shells', '-NoBuild')
            $alone = Get-TreeRun ($run.Lines[-1] -replace '^.*(run_\d+).*$', '$1')
            Check ($run.Code -eq 0 -and @($alone.Json.suites).Count -eq 1 -and $alone.Json.suites[0].interpreter.edition -eq 'Desktop' -and $alone.Json.totals.skippedParts -eq 1) "PowerShell 7 that was found but not used covers nothing: $($run.Text)"
            $run = Invoke-Runner @('-Filter', 'interpreters', '-NoBuild') @{ TEST_CORE_FAILS = '1' }
            $failed = Get-TreeRun ($run.Lines[-1] -replace '^.*(run_\d+).*$', '$1')
            Check ($run.Code -eq 1 -and $failed.Json.suites[1].status -eq 'FAIL' -and $failed.Json.totals.skippedParts -eq 1) "nor does one whose suite failed: $($run.Text)"
        } else { Write-Host 'skipped: only one interpreter is installed, so parts for PowerShell 7 only were not compared' }

        $everything = @(Get-ChildItem -LiteralPath $logs -Recurse -File | ForEach-Object { Read-Text $_.FullName }) -join "`n"
        Check (-not $everything.Contains($work) -and -not $everything.Contains('correct-horse')) 'no log names this folder or a secret of the environment'
    } finally { foreach ($name in $before.Keys) { [Environment]::SetEnvironmentVariable($name, $before[$name]) } }
} finally {
    if ($script:Validation) { foreach ($writer in $script:Validation.SuiteWriter, $script:Validation.Writer) { if ($writer) { $writer.Dispose() } } }
    Remove-TestTempDirectory $fixture
}

Write-Host "$script:checks checks, $script:failures failed"
exit $(if ($script:failures) { 1 } else { 0 })
