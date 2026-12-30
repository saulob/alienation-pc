# Reports of tools\test.ps1: one numbered folder per run under build\logs\validation (ALN_VALIDATION_ROOT overrides it) with
# validation.log, summary.txt, summary.json and suites\, and latest\ as a whole copy of the last run that ended. Everything
# is sanitised before it is written. Needs _progress.ps1 and _test_history.ps1; works in Windows PowerShell 5.1 and 7.

$script:Validation = $null
$script:ValidationFailed = 'FAIL', 'TIMEOUT', 'NOT BUILT'

# ---- text

function ConvertTo-PlainText([string]$Text) {
    $Text = $Text -replace '\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)|\x1b\[[0-?]*[ -/]*[@-~]|\x1b[@-Z\\-_]', ''
    $Text = $Text -replace '\r\n?', "`n"
    return $Text -replace '[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]', ''
}

function Get-ValidationSecrets {
    $names = 'PASSWORD|PASSWD|SECRET|TOKEN|STOREPASS|KEYPASS|API_?KEY|ACCESS_?KEY|PRIVATE_?KEY|CREDENTIAL|COOKIE'
    $values = @(Get-ChildItem Env: | Where-Object { $_.Name -match $names } | ForEach-Object { "$($_.Value)".Trim() })
    return @($values | Where-Object { $_.Length -ge 6 } | Select-Object -Unique | Sort-Object -Property Length -Descending)
}

# One folder as Windows, JSON, MSYS2 and WSL write it.
function ConvertTo-PathPattern([string]$Path) {
    $parts = @($Path -split '[\\/]+' | Where-Object { $_ })
    $head = if ($parts[0] -match '^([A-Za-z]):$') { '(?<![A-Za-z0-9])(?:{0}:|/(?:mnt/|cygdrive/)?{0}(?=/))' -f $Matches[1] } else { '/' + [regex]::Escape($parts[0]) }
    return (@($head) + @($parts | Select-Object -Skip 1 | ForEach-Object { [regex]::Escape($_) })) -join '[\\/]{1,2}'
}

function New-ValidationProtector([string]$Root, [string[]]$Secrets = @()) {
    $key = '-----{0} [A-Z ]*PRIVATE KEY-{{5}}'
    $body = '(?>(?:[ \t]*(?:[A-Za-z0-9+/=]{4,}|(?:Proc-Type|DEK-Info):[^\n]*)[ \t]*(?:\n|\z))*)'
    $rules = New-Object System.Collections.Generic.List[object]
    $add = { param($Pattern, $With) $rules.Add([pscustomobject]@{ Regex = (New-Object regex($Pattern, 'IgnoreCase, CultureInvariant')); With = $With }) }
    & $add (($key -f 'BEGIN') + '[^\n]*?' + ($key -f 'END')) '***'
    & $add '\b((?:proxy-)?authorization["'']?\s*[:=]\s*["'']?)(?:(?:basic|bearer|digest|negotiate|token)\s+)?[^\s"'',;]+' '$1***'
    & $add '\bbearer\s+(?=[^\s"'']*\d)[A-Za-z0-9._~+/=-]{12,}' 'Bearer ***'
    & $add '\b((?:set-)?cookie["'']?\s*[:=]\s*)[^\n]+' '$1***'
    & $add '(?<![a-z0-9+.-])([a-z0-9+.-]+://)[^/\s@"'']+@' '$1***@'
    & $add '((?:(?<![\w-])[\w-]*(?:password|passwd|secret|token|storepass|keypass|api[_-]?key|access[_-]?key|credential)\w*["'']?\s*[=:]|\bpwd\s*=)\s*)("[^"\n]*"|''[^''\n]*''|[^\s,;&]+)' '$1***'
    & $add '\b(?:gh[pousr]_|github_pat_|xox[a-z]-|sk-|AKIA)[A-Za-z0-9_-]{16,}|\beyJ[\w-]{8,}\.[\w-]{8,}\.[\w-]+' '***'
    & $add '(?<![\w.+-])(?!git@)[\w.+-]+@(?:[\w-]+\.)+[a-z]{2,}\b' '***@***'
    if ($Root) {
        $pattern = ConvertTo-PathPattern $Root
        & $add "$pattern[\\/]{1,2}(?=\w|\.\w)" ''
        & $add "$pattern(?![\w-])" '.'
    }
    foreach ($place in @(@([IO.Path]::GetTempPath(), '%TEMP%'), @([Environment]::GetFolderPath('UserProfile'), '%USERPROFILE%'))) {
        if ($place[0] -and $place[0].Length -gt 3) { & $add ((ConvertTo-PathPattern $place[0]) + '(?![\w-])') $place[1] }
    }
    if ([Environment]::UserName.Length -ge 2) { & $add ('(?<=[\\/])' + [regex]::Escape([Environment]::UserName) + '(?=[\\/\s"'':;,)]|$)') '%USERNAME%' }
    if ([Environment]::MachineName.Length -ge 4) { & $add ('\b' + [regex]::Escape([Environment]::MachineName) + '\b') '%COMPUTERNAME%' }
    return [pscustomobject]@{
        Secrets = @($Secrets); Rules = $rules; InKey = $false
        KeyOpen = (New-Object regex((($key -f 'BEGIN') + '[ \t]*(?:\n|\z)' + $body + '(?:[ \t]*' + ($key -f 'END') + ')?')))
        KeyRest = (New-Object regex(('\A' + $body + '(?:[ \t]*' + ($key -f 'END') + ')?')))
    }
}

# A private key may arrive in two pieces of output: InKey remembers that the last piece ended inside one.
function Protect-ValidationText([string]$Text, $Protector) {
    if (-not $Text) { return $Text }
    if ($Protector.InKey) {
        $rest = $Protector.KeyRest.Match($Text)
        $Protector.InKey = $rest.Length -eq $Text.Length -and -not $rest.Value.Contains('-----')
        $Text = '***' + $Text.Substring($rest.Length)
    }
    $last = $Protector.KeyOpen.Matches($Text) | Select-Object -Last 1
    if ($last) {
        if ($last.Index + $last.Length -eq $Text.Length -and $last.Value -notmatch '-----END') { $Protector.InKey = $true }
        $Text = $Protector.KeyOpen.Replace($Text, "***`n")
    }
    foreach ($secret in $Protector.Secrets) { if ($Text.Contains($secret)) { $Text = $Text.Replace($secret, '***') } }
    foreach ($rule in $Protector.Rules) { $Text = $rule.Regex.Replace($Text, $rule.With) }
    return $Text
}

function Format-RunTime([double]$Seconds) {
    if ($Seconds -lt 120) { return '{0}s' -f [int][Math]::Round((ConvertTo-SafeSeconds $Seconds)) }
    return Format-Elapsed $Seconds
}

function Format-Number([long]$Value) { return $Value.ToString('N0') }

function Format-Plural([long]$Count, [string]$Name) { return '{0} {1}{2}' -f (Format-Number $Count), $Name, $(if ($Count -eq 1) { '' } else { 's' }) }

# ---- output of a program that is still writing it

function New-OutputReader([string]$Path, [int]$CodePage = 0) {
    return [pscustomobject]@{ Path = $Path; Position = [long]0; Rest = (New-Object byte[] 0); CodePage = $CodePage; Lines = (New-Object System.Collections.Generic.List[string]) }
}

# UTF-8, or the code page of a program that writes something else.
function ConvertFrom-OutputBytes([byte[]]$Bytes, [int]$Count, [int]$CodePage) {
    try { return (New-Object Text.UTF8Encoding($false, $true)).GetString($Bytes, 0, $Count) } catch { $null = $_ }
    try { if ($CodePage -gt 0) { return [Text.Encoding]::GetEncoding($CodePage).GetString($Bytes, 0, $Count) } } catch { $null = $_ }
    return [Text.Encoding]::UTF8.GetString($Bytes, 0, $Count)
}

# The whole lines written since the last call; -End also takes a last line without a line break.
function Read-OutputLines($Reader, [switch]$End) {
    $new = New-Object System.Collections.Generic.List[string]
    $stream = $null
    try {
        $stream = New-Object IO.FileStream($Reader.Path, [IO.FileMode]::Open, [IO.FileAccess]::Read, ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
        $null = $stream.Seek($Reader.Position, [IO.SeekOrigin]::Begin)
        while ($true) {
            $room = [int][Math]::Min([long]1MB, [Math]::Max([long]0, $stream.Length - $Reader.Position))
            $held = $Reader.Rest.Length
            $bytes = New-Object byte[] ($held + $room)
            [Array]::Copy($Reader.Rest, $bytes, $held)
            $read = if ($room) { $stream.Read($bytes, $held, $room) } else { 0 }
            $Reader.Position += $read
            $size = $held + $read
            $last = $read -eq 0
            $cut = if ($last -and $End) { $size } elseif ($size) { [Array]::LastIndexOf($bytes, [byte]10, $size - 1, $size) + 1 } else { 0 }
            $Reader.Rest = New-Object byte[] ($size - $cut)
            [Array]::Copy($bytes, $cut, $Reader.Rest, 0, $size - $cut)
            if ($cut) {
                $lines = (ConvertFrom-OutputBytes $bytes $cut $Reader.CodePage) -split "\r?\n"
                $keep = if ($lines[-1] -eq '') { $lines.Count - 1 } else { $lines.Count }
                for ($i = 0; $i -lt $keep; $i++) { $new.Add($lines[$i]) }
            }
            if ($last) { break }
        }
    } catch [IO.IOException] { $null = $_ } finally { if ($stream) { $stream.Dispose() } }
    $Reader.Lines.AddRange($new)
    return , $new.ToArray()
}

# ---- what failed

# Most telling first: an assertion, the compiler, the linker, an exception, a missing dependency, a time limit, a crash; the
# closing line that only counts failures says nothing the others do not.
function Get-ValidationFailureRank([string]$Line) {
    if ($Line -match '^(FAIL|FAILED): .*\bexited with \d+$|^FAILED:? \(?\d+ (of \d+|failures?)|failing tests:?$') { return 9 }
    if ($Line -match '^TIMEOUT\b') { return 7 }
    if ($Line -match '^CRASH\b|\b0xC0000\w+\b') { return 8 }
    if ($Line -match '\bundefined (symbol|reference)\b|\bld(\.lld)?: error\b|\bduplicate symbol\b') { return 3 }
    if ($Line -match '\b(fatal )?error:|^CMake Error') { return 2 }
    if ($Line -match '^\s*[\w.]*(Error|Exception):') { return 4 }
    if ($Line -match '^ERROR:.*(not found|missing)|\bnot installed\b') { return 6 }
    if ($Line -match '^ninja: |^FAILED: (\[code=\d+\] )?\S+\.(obj|o|exe|dll|a|lib)\b') { return 8 }
    return 1
}

# Every failure line with the lines that explain it, repeats counted, the most telling first. What a test prints for a check
# that passed is never a failure.
function Get-ValidationFailures([string[]]$Lines) {
    $pattern = '^\s*\|?\s*FAIL(ED)?\b|^\s*\[fail\s*\]|^\s*not ok\b|^\s*\u2716|\b(error|fatal error):|^ERROR:|^\s*[\w.]*(Error|Exception):|' +
        '\bundefined (symbol|reference)\b|^CMake Error|\bAssertion\b.*\bfailed|^ninja: (error|build stopped)|^TIMEOUT\b'
    $passed = '^\s*(\[(ok|pass|skip|note)\s*\]|ok\s|PASS\b)'
    $found = [ordered]@{}
    $entry = $null
    $before = ''
    foreach ($raw in $Lines) {
        $line = (ConvertTo-PlainText $raw).TrimEnd()
        $text = $line.Trim()
        if (-not $text) { $entry = $null; continue }
        $thrown = $line -match '^\S{1,3} .+\.ps1:\d+ \S+:\d+$' -and $before
        if ($thrown -or ($line -cnotmatch $passed -and $line -cmatch $pattern)) {
            if ($thrown) { $text = "$before ($(($text -split ' ', 2)[1]))" }
            if ($found.Contains($text)) { $found[$text].Count++; $entry = $null; continue }
            if ($found.Count -ge 100) { break }
            $entry = [pscustomobject]@{ Text = $text; Count = 1; Context = @(); Rank = $(if ($thrown) { 4 } else { Get-ValidationFailureRank $text }); Order = $found.Count }
            $found[$text] = $entry
        } elseif ($entry -and $entry.Context.Count -lt 5 -and $line -cmatch '^\s+\S|^>>>|^(expected|actual|observed|got|value)\b|^Line\s+\|') {
            $entry.Context += $line
            # PowerShell 7 gives the place first and the message last, below the quoted source line.
            if ($entry.Text -match '^\w*(?:Error|Exception): (.+\.ps1:\d+)$' -and $line -match '^\s+\|\s+([^\s~].*)$') { $entry.Text = "$($Matches[1]) ($(($entry.Text -split ': ', 2)[1]))" }
        } else { $entry = $null }
        $before = $text
    }
    return @($found.Values | Sort-Object -Property Rank, Order)
}

# src/a.cpp:12: message, for a compiler error of clang or gcc.
function Format-FailureText([string]$Text) {
    if ($Text -match '^(.*?[^\s:]+\.\w+):(\d+):\d+: (?:fatal )?error: (.+)$') { return '{0}:{1}: {2}' -f $Matches[1], $Matches[2], $Matches[3] }
    $short = $Text -replace '^\s*(?:\[fail\s*\]|FAIL(?:ED)?\b:?|not ok\b(?: \d+)?(?: -)?|\u2716|ERROR:)\s*', ''
    if ($short) { return $short }
    return $Text
}

function Get-ValidationWarnings([string[]]$Lines) {
    return @($Lines | Where-Object { $_ -match '(?i)^\s*warning\b|\bwarning:' } | ForEach-Object { (ConvertTo-PlainText $_).Trim() } | Select-Object -Unique)
}

# ---- the run

# What a run covers: every suite, a filter, or the suites registered for issues or for a bug report.
function New-ValidationSelection([string]$Filter, [int[]]$Issue, [int]$Selected, [int]$Available, [string]$Report = '') {
    $issues = @($Issue | Where-Object { $_ })
    $kind = if ($issues.Count) { 'issue' } elseif ($Report) { 'report' } elseif ($Filter) { 'filter' } else { 'full' }
    $text = switch ($kind) { 'issue' { "issue$(if ($issues.Count -gt 1) { 's' }) $($issues -join ', ')" } 'report' { $Report } 'filter' { "filter '$Filter'" } default { 'every suite' } }
    return [pscustomobject]@{ Kind = $kind; Filter = $Filter; Issues = $issues; Report = $Report; Registered = ($kind -in 'issue', 'report'); Selected = $Selected; Available = $Available; Partial = ($kind -ne 'full'); Text = $text }
}

function Format-IssueNumbers([int[]]$Numbers) { return @($Numbers | ForEach-Object { "#$_" }) -join ' ' }

# Which issues a suite belongs to, when the run covers more than one.
function Get-ValidationSuiteNote($Suite) {
    if ($script:Validation.Selection.Issues.Count -gt 1) { return " | $(Format-IssueNumbers $Suite.Issues)" }
    return ''
}

function Get-ValidationGitFacts([string]$Root) {
    $facts = [ordered]@{ Branch = ''; Commit = ''; Modified = $null }
    if (-not (Get-Command git -CommandType Application -ErrorAction SilentlyContinue)) { return $facts }
    $preference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $facts.Commit = "$(& git -C $Root rev-parse --short=12 HEAD 2>$null)".Trim()
        $facts.Branch = "$(& git -C $Root branch --show-current 2>$null)".Trim()
        $status = @(& git -C $Root status --porcelain 2>$null)
        if ($LASTEXITCODE -eq 0) { $facts.Modified = $status.Count -gt 0 }
    } catch { $null = $_ } finally { $ErrorActionPreference = $preference }
    return $facts
}

# The log is created exclusively, so two runs that pick the same number never share a folder.
function New-ValidationRunDirectory([string]$Root) {
    $null = [IO.Directory]::CreateDirectory($Root)
    $number = [long]1
    foreach ($directory in [IO.Directory]::GetDirectories($Root, 'run_*')) {
        if ([IO.Path]::GetFileName($directory) -match '^run_(\d{1,15})$') { $number = [Math]::Max($number, [long]$Matches[1] + 1) }
    }
    for ($last = $number + 1000; $number -lt $last; $number++) {
        $path = Join-Path $Root ('run_{0:D3}' -f $number)
        if (Test-Path -LiteralPath $path) { continue }
        $null = [IO.Directory]::CreateDirectory($path)
        $log = Join-Path $path 'validation.log'
        try { $stream = New-Object IO.FileStream($log, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::Read) }
        catch { if (Test-Path -LiteralPath $log) { continue }; throw }
        $null = [IO.Directory]::CreateDirectory((Join-Path $path 'suites'))
        return [pscustomobject]@{ Path = $path; Name = (Split-Path $path -Leaf); Writer = (New-ValidationWriter $stream) }
    }
    throw "no free run folder in $Root"
}

function New-ValidationWriter([IO.Stream]$Stream) {
    $writer = New-Object IO.StreamWriter($Stream, (New-Object Text.UTF8Encoding($false)))
    $writer.AutoFlush = $true
    return $writer
}

# Reports never decide a run: when they cannot be written, the run goes on and its last lines say so.
function Start-Validation([string]$RepoRoot, [string]$Root, $Facts, $Selection, $Suites, [bool]$Detail = $false, $Clock = [Diagnostics.Stopwatch]::StartNew()) {
    $script:Validation = [pscustomobject]@{
        RepoRoot = $RepoRoot; Root = $Root; Directory = ''; Name = ''; Log = ''; Writer = $null; SuiteWriter = $null; WriteProblem = ''
        Facts = $Facts; Selection = $Selection; Suites = @($Suites); Detail = $Detail; Clock = $Clock; Started = ([datetime]::Now - $Clock.Elapsed)
        Finished = $null; State = 'RUNNING'; Current = $null; LastSave = 0.0; Timing = @(); Protector = (New-ValidationProtector $RepoRoot (Get-ValidationSecrets))
        Problems = (New-Object System.Collections.Generic.List[object]); NotRun = (New-Object System.Collections.Generic.List[object])
        Stages = (New-Object System.Collections.Generic.List[object]); Skipped = (New-Object System.Collections.Generic.List[object])
        Warnings = (New-Object System.Collections.Generic.List[string])
    }
    $v = $script:Validation
    try {
        $run = New-ValidationRunDirectory $Root
        $v.Directory = $run.Path
        $v.Name = $run.Name
        $v.Writer = $run.Writer
        $log = Join-Path $run.Path 'validation.log'
        $inside = $RepoRoot.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
        $v.Log = if ($log.StartsWith($inside, [StringComparison]::OrdinalIgnoreCase)) { $log.Substring($inside.Length) } else { Join-Path $run.Name 'validation.log' }
    } catch { Set-ValidationWriteProblem $_ }
    $head = @("$($Facts['Project']) validation $($v.Name)", ('Started         {0:yyyy-MM-dd HH:mm:ss zzz}' -f $v.Started))
    foreach ($name in $Facts.Keys) { if ("$($Facts[$name])") { $head += '{0,-15} {1}' -f $name, $Facts[$name] } }
    $head += '{0,-15} {1} ({2} of {3} suites)' -f 'Selection', $Selection.Text, $Selection.Selected, $Selection.Available
    $head += 'Output          stdout and stderr of every suite, in the order they were written'
    $head += 'Suites'
    foreach ($suite in $v.Suites) { $head += '  {0:D3} {1}{2}' -f $suite.Number, $suite.Name, (Get-ValidationSuiteNote $suite) }
    Write-ValidationText ($head -join "`n") $false
    Save-ValidationSummary
}

# Id stays the same from run to run; Interpreter (_powershell.ps1) is only for a PowerShell suite.
function New-ValidationSuite([int]$Number, [string]$Section, [string]$Name, [string]$Title, [string]$Id = $Name, $Interpreter = $null, [string]$Platform = '', [int[]]$Issues = @(), [int]$Expected = 0) {
    $slug = ($Title.ToLowerInvariant() -replace '[^a-z0-9.]+', '-').Trim('-', '.')
    if ($slug.Length -gt 60) { $slug = $slug.Substring(0, 60).TrimEnd('-', '.') }
    if (-not $slug) { $slug = 'suite' }
    return [pscustomobject]@{
        Number = $Number; Section = $Section; Name = $Name; Title = $Title; Log = ('suites/{0:D3}-{1}.log' -f $Number, $slug); Status = 'NOT RUN'; Cause = ''
        ExitCode = $null; Started = $null; Seconds = 0.0; Checks = [long]0; Summary = ''; Reason = ''; Failures = @(); Skipped = @(); Id = $Id; Interpreter = $Interpreter; Platform = $Platform; Expected = $Expected; Mutations = @(); Report = @(); Issues = @($Issues | Where-Object { $_ })
    }
}

# Counter-proofs a suite reports: copies of the tested code with one mistake, which its checks must notice. DETECTED means
# that the check passes on the code itself, that the mistake ran and that the check saw its symptom; nothing else counts.
# One mistake may be checked against several properties: each is a counter-proof of its own.
$script:MutationOutcomes = '(DETECTED|SURVIVED|BASELINE FAILED|NOT EXERCISED|INFRASTRUCTURE ERROR)'
$script:MutationRecord = "^MUTATION $script:MutationOutcomes (\S+) \| property: (.+?) \| expected: (.+?) \| observed: (.+?)\s*$"
function Get-ValidationMutations([string[]]$Lines) {
    $found = [ordered]@{}
    foreach ($line in $Lines) {
        if ($line -cnotmatch $script:MutationRecord) { continue }
        $key = "$($Matches[2])|$($Matches[3])"
        if ($found.Contains($key) -and -not $found[$key].Detected) { continue }
        $found[$key] = [pscustomobject]@{ Id = $Matches[2]; Property = $Matches[3]; Expected = $Matches[4]; Observed = $Matches[5]; Outcome = $Matches[1]; Detected = $Matches[1] -ceq 'DETECTED' }
    }
    return @($found.Values)
}

# The last count a suite reported; -1 when it reported none.
function Get-ValidationChecks([string[]]$Lines) {
    $checks = -1
    foreach ($line in $Lines) { if ($line -match '(\d+) checks') { $checks = [int]$Matches[1] } }
    return $checks
}

# What the count says of a suite that ended with 0; nothing when it is enough. A test program that never says how many checks
# ran may have run none. One whose parts were all skipped, for want of a game or a tool, did not run.
function Get-ValidationCheckProblem([string]$Kind, [int]$Checks, [int]$MinChecks, [string[]]$Lines) {
    $problem = { param($Status, $Text) [pscustomobject]@{ Status = $Status; Text = $Text } }
    if ($Kind -in 'exe', 'hle', 'linux' -and $Checks -le 0) {
        $skipped = @($Lines | Where-Object { $_ -match '^\s*skipped\b' })
        if ($skipped.Count -and $MinChecks -le 0) { return & $problem 'NOT RUN' "nothing was checked: $($skipped[0].Trim())" }
        return & $problem 'FAIL' 'exit code 0, but no check was reported'
    }
    if ($MinChecks -gt 0 -and $Checks -lt $MinChecks) { return & $problem 'FAIL' "only $([Math]::Max($Checks, 0)) checks ran; this suite has at least $MinChecks (coverage shrank)" }
}

# The builds a suite is for and never named in its output (tests\game_build_run.h); a suite that passed without them checked less.
function Get-ValidationUnreadBuilds([string[]]$Lines, [string[]]$Builds) {
    $read = @($Lines | ForEach-Object { if ($_ -cmatch '^\s*GAME BUILD (\S+) read\s*$') { $Matches[1] } })
    return @($Builds | Where-Object { $_ -and $read -cnotcontains $_ })
}

# Records another message of the program tore: what they said is lost, so they never pass unnoticed.
function Get-ValidationTornMutations([string[]]$Lines) {
    return @($Lines | Where-Object { $_ -cmatch "MUTATION $script:MutationOutcomes " -and ($_ -cnotmatch $script:MutationRecord -or $_ -cmatch 'GPU \[[\w.]+\] <\w+>') })
}

# Every counter-proof registered for the suites has one place here: a suite that never ran leaves all of its own not executed,
# and one whose mistake or harness did not run is no execution either.
function Get-MutationCounts($Suites) {
    $count = @{}
    foreach ($outcome in 'DETECTED', 'SURVIVED', 'BASELINE FAILED', 'NOT EXERCISED', 'INFRASTRUCTURE ERROR') { $count[$outcome] = @($Suites | ForEach-Object { $_.Mutations } | Where-Object { $_.Outcome -ceq $outcome }).Count }
    $expected = 0
    $unreported = 0
    foreach ($suite in $Suites) {
        $wanted = [Math]::Max([int]$suite.Expected, @($suite.Mutations).Count)
        $expected += $wanted
        $unreported += $wanted - @($suite.Mutations).Count
    }
    return [pscustomobject]@{
        Expected = $expected; Executed = $count['DETECTED'] + $count['SURVIVED'] + $count['BASELINE FAILED']; Detected = $count['DETECTED']; Survived = $count['SURVIVED']
        BaselineFailed = $count['BASELINE FAILED']; NotExecuted = $count['NOT EXERCISED'] + $unreported; Infrastructure = $count['INFRASTRUCTURE ERROR']; Unreported = $unreported
    }
}

function Get-MutantCount($Suites) { return [int](@($Suites | ForEach-Object { @($_.Mutations | ForEach-Object { $_.Id } | Select-Object -Unique).Count }) | Measure-Object -Sum).Sum }

function Write-ValidationText([string]$Text, [bool]$InSuite) {
    $v = $script:Validation
    if ($null -eq $v) { return }
    $Text = (Protect-ValidationText (ConvertTo-PlainText $Text) $v.Protector) -replace "`n", [Environment]::NewLine
    try { if ($v.Writer) { $v.Writer.WriteLine($Text) } } catch { $v.Writer = $null; Set-ValidationWriteProblem $_ }
    try { if ($InSuite -and $v.SuiteWriter) { $v.SuiteWriter.WriteLine($Text) } } catch { $v.SuiteWriter = $null; Set-ValidationWriteProblem $_ }
}

function Set-ValidationWriteProblem($ErrorRecord) {
    if (-not $script:Validation.WriteProblem) { $script:Validation.WriteProblem = $ErrorRecord.Exception.Message }
}

# Output of the running suite or stage: to the logs, and to the terminal with -Detail.
function Write-Validation([string[]]$Lines) {
    if ($null -eq $script:Validation -or $null -eq $Lines -or $Lines.Count -eq 0) { return }
    $text = $Lines -join "`n"
    Write-ValidationText $text $true
    if ($script:Validation.Detail) { Write-Host (Protect-ValidationText (ConvertTo-PlainText $text) $script:Validation.Protector) }
}

function Write-ValidationEvent([string]$Text) { Write-ValidationText ('[{0:HH:mm:ss}] {1}' -f [datetime]::Now, $Text) $false }

function Set-ValidationStage([string]$Name) {
    $v = $script:Validation
    $now = $v.Clock.Elapsed.TotalSeconds
    if ($v.Stages.Count) { $v.Stages[$v.Stages.Count - 1].Seconds = [Math]::Round($now - $v.Stages[$v.Stages.Count - 1].Start, 2) }
    if (-not $Name) { return }
    $v.Stages.Add([pscustomobject]@{ Name = $Name; Start = $now; Seconds = 0.0 })
    Write-ValidationEvent "STAGE $Name"
}

function Protect-ValidationValue([string]$Text) { return (Protect-ValidationText (ConvertTo-PlainText $Text) $script:Validation.Protector).Trim() }

function Protect-ValidationFailures($Failures) {
    return @($Failures | Select-Object -First 20 | ForEach-Object {
            [pscustomobject]@{ Text = (Protect-ValidationValue $_.Text); Count = $_.Count; Context = @($_.Context | ForEach-Object { Protect-ValidationText $_ $script:Validation.Protector }) }
        })
}

function Add-ValidationWarnings([string[]]$Lines) {
    foreach ($line in Get-ValidationWarnings $Lines) {
        $text = Protect-ValidationValue $line
        if (-not $script:Validation.Warnings.Contains($text)) { $script:Validation.Warnings.Add($text) }
    }
}

# A failure outside the suites: preparation, the build of the test targets or the cleanup. It fails every issue of the run,
# or only $Issues; with -InSuites, those of the suites it stopped.
# A stopped program can hold a file a moment longer. Returns why the folder is still there, or nothing.
function Remove-RunFolder($Fixture, [double]$LimitSeconds = 15, [scriptblock]$Remove = { param($folder) Remove-TestTempDirectory $folder },
    [scriptblock]$Elapsed = { $watch.Elapsed.TotalSeconds }, [scriptblock]$Pause = { [Threading.Thread]::Sleep(200) }) {
    $watch = [Diagnostics.Stopwatch]::StartNew()
    while (Test-Path -LiteralPath $Fixture.Path) {
        try { $null = & $Remove $Fixture; break }
        catch {
            if ((& $Elapsed) -ge $LimitSeconds) { return $_.Exception.Message }
            & $Pause
        }
    }
    return ''
}

function Add-ValidationProblem([string]$Stage, [string]$Reason, [string[]]$Lines = @(), [int[]]$Issues = $script:Validation.Selection.Issues, [switch]$InSuites) {
    $v = $script:Validation
    $failures = @(Get-ValidationFailures $Lines)
    $first = if ($failures.Count) { Format-FailureText $failures[0].Text } else { @($Reason -split "\r?\n")[0] }
    $v.Problems.Add([pscustomobject]@{ Stage = $Stage; Reason = (Protect-ValidationValue $first); Detail = (Protect-ValidationValue $Reason); Failures = @(Protect-ValidationFailures $failures); Issues = $(if ($InSuites) { @() } else { @($Issues) }) })
    Write-ValidationEvent "FAIL $Stage"
    Write-ValidationText $Reason $false
}

function Start-ValidationSuite($Suite) {
    $v = $script:Validation
    $v.Current = $Suite
    $Suite.Started = [datetime]::Now
    $Suite.Status = 'RUNNING'
    if ($v.Directory) {
        try {
            $path = Join-Path $v.Directory $Suite.Log
            $v.SuiteWriter = New-ValidationWriter (New-Object IO.FileStream($path, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::Read))
        } catch { Set-ValidationWriteProblem $_ }
    }
    Write-ValidationText '' $false
    Write-ValidationText ('[{0:HH:mm:ss}] SUITE {1:D3}/{2:D3} {3}' -f $Suite.Started, $Suite.Number, $v.Suites.Count, $Suite.Name) $true
    Write-ValidationText "title: $($Suite.Title) | section: $($Suite.Section) | log: $($Suite.Log)" $true
    if ($Suite.Interpreter) { Write-ValidationText "interpreter: $(Format-Interpreter $Suite.Interpreter)" $true }
}

function Complete-ValidationSuite($Suite, [string]$Status, [double]$Seconds, $ExitCode = $null, [string[]]$Lines = @(), [string]$Problem = '', [string]$Cause = '') {
    $v = $script:Validation
    $Suite.Status = $Status
    $Suite.Seconds = [Math]::Round((ConvertTo-SafeSeconds $Seconds), 2)
    $Suite.ExitCode = $ExitCode
    $Suite.Cause = $Cause
    if ($Status -in $script:ValidationFailed) {
        $found = @(Get-ValidationFailures $Lines)
        $Suite.Failures = @(Protect-ValidationFailures $found)
        $reason = if ($Problem) { $Problem } elseif ($found.Count) { Format-FailureText $found[0].Text } else { "$(@($Lines | Where-Object { "$_".Trim() }) | Select-Object -Last 1)" }
        $Suite.Reason = Protect-ValidationValue $(if ($reason) { $reason } else { "exit code $ExitCode, without output" })
    } elseif ($Problem) { $Suite.Reason = Protect-ValidationValue $Problem }
    $Suite.Summary = Protect-ValidationValue $Suite.Summary
    $Suite.Report = @($Lines | Where-Object { $_ -cmatch '^REPORT .*\S' } | ForEach-Object { (Protect-ValidationText (ConvertTo-PlainText $_.Substring(7)) $v.Protector).TrimEnd() })
    Add-ValidationWarnings $Lines
    $line = '[{0:HH:mm:ss}] {1} after {2}' -f [datetime]::Now, $Status, (Format-ShortDuration $Seconds)
    if ($null -ne $ExitCode) { $line += " | exit code $ExitCode" }
    if ($Suite.Checks) { $line += " | $($Suite.Checks) checks" }
    if ($Suite.Reason) { $line += " | $($Suite.Reason)" }
    Write-ValidationText $line $true
    try { if ($v.SuiteWriter) { $v.SuiteWriter.Dispose() } } catch { Set-ValidationWriteProblem $_ }
    $v.SuiteWriter = $null
    $v.Current = $null
    if ($v.Clock.Elapsed.TotalSeconds - $v.LastSave -ge 10) { Save-ValidationSummary }
}

function Add-ValidationSkippedPart($Suite, [string]$Reason) {
    $text = Protect-ValidationValue $Reason
    if ($Suite.Skipped -contains $text) { return }
    $Suite.Skipped += $text
    $script:Validation.Skipped.Add([pscustomobject]@{ Suite = $Suite.Name; Reason = $text })
}

# ---- the result

# The one place that counts: a target that did not build is one failure of the build, not one more for each of its suites.
function Get-ValidationTotals {
    $v = $script:Validation
    $count = @{}
    foreach ($status in 'PASS', 'FAIL', 'TIMEOUT', 'NOT BUILT', 'INTERRUPTED', 'NOT RUN', 'RUNNING') { $count[$status] = @($v.Suites | Where-Object { $_.Status -eq $status }).Count }
    $checks = [long]0
    foreach ($suite in $v.Suites) { $checks += $suite.Checks }
    $proofs = Get-MutationCounts $v.Suites
    return [ordered]@{
        suites = $v.Suites.Count; passed = $count['PASS']; failed = $count['FAIL']; timedOut = $count['TIMEOUT']; notBuilt = $count['NOT BUILT']
        interrupted = $count['INTERRUPTED']; notRun = $count['NOT RUN'] + $v.NotRun.Count; skippedParts = $v.Skipped.Count
        failures = $v.Problems.Count + $count['FAIL'] + $count['TIMEOUT']; checks = $checks
        mutations = $proofs.Expected - $proofs.Unreported; mutationsDetected = $proofs.Detected; mutants = (Get-MutantCount $v.Suites)
        mutationsExpected = $proofs.Expected; mutationsExecuted = $proofs.Executed; mutationsSurvived = $proofs.Survived; mutationsBaselineFailed = $proofs.BaselineFailed
        mutationsNotExecuted = $proofs.NotExecuted; mutationsInfrastructure = $proofs.Infrastructure
    }
}

# A platform that did not run everything registered for it is not validated, whatever the rest did.
function Get-ValidationPlatforms($Suites = $script:Validation.Suites) {
    foreach ($group in ($Suites | Where-Object { $_.Platform } | Group-Object Platform | Sort-Object { $_.Group[0].Number })) {
        $states = @($group.Group | ForEach-Object { $_.Status })
        $state = if (@($states | Where-Object { $_ -in $script:ValidationFailed }).Count) { 'FAIL' } elseif (@($states | Where-Object { $_ -ne 'PASS' }).Count) { 'NOT VALIDATED' } else { 'PASS' }
        [pscustomobject]@{ Name = $group.Name; State = $state }
    }
}

function Get-ValidationShare($Suites, [int]$Problems = 0) {
    $passed = @($Suites | Where-Object { $_.Status -eq 'PASS' }).Count
    $proofs = Get-MutationCounts $Suites
    $checks = [long]0
    foreach ($suite in $Suites) { $checks += $suite.Checks }
    $state = if ($script:Validation.State -eq 'RUNNING') { 'RUNNING' } elseif ($Problems -or -not $passed -or $passed -ne $Suites.Count) { 'FAIL' } else { 'PASS' }
    return [pscustomobject]@{ State = $state; Platforms = @(Get-ValidationPlatforms $Suites); Suites = $Suites; Passed = $passed; Checks = $checks; Mutations = $proofs.Expected - $proofs.Unreported; Detected = $proofs.Detected; Expected = $proofs.Expected }
}

# Each issue by its own suites: one that several share counts for all of them, and only once in the totals of the run.
function Get-ValidationIssues {
    $v = $script:Validation
    foreach ($number in $v.Selection.Issues) {
        $suites = @($v.Suites | Where-Object { $_.Issues -contains $number })
        $share = Get-ValidationShare $suites (@($v.Problems | Where-Object { $_.Issues -contains $number }).Count)
        $share | Add-Member -NotePropertyMembers @{ Number = $number; Shared = @($suites | Where-Object { $_.Issues.Count -gt 1 }).Count } -PassThru
    }
}

function Get-ValidationIssueLines {
    $v = $script:Validation
    if ($v.Selection.Issues.Count -lt 2) { return }
    $line = {
        param([string]$Name, $Share)
        $parts = @("$($Share.State)  $Name") + @($Share.Platforms | ForEach-Object { "$($_.Name) $($_.State)" })
        (@($parts) + "$($Share.Passed)/$($Share.Suites.Count) suites" + "$(Format-Plural $Share.Checks 'check')" + "Mutations $($Share.Detected)/$($Share.Expected)") -join ' | '
    }
    foreach ($issue in Get-ValidationIssues) { & $line "#$($issue.Number)" $issue }
    $shared = @($v.Suites | Where-Object { $_.Issues.Count -gt 1 })
    if ($shared.Count) { & $line 'shared by several' (Get-ValidationShare $shared) }
}

function Get-ValidationFailureList {
    $v = $script:Validation
    foreach ($problem in $v.Problems) { [pscustomobject]@{ Name = $problem.Stage; Real = $problem.Stage; Status = 'FAIL'; Reason = $problem.Reason; Failures = $problem.Failures; Log = 'validation.log'; Cause = $problem.Stage } }
    foreach ($suite in $v.Suites) {
        if ($suite.Status -notin 'FAIL', 'TIMEOUT') { continue }
        [pscustomobject]@{ Name = ($suite.Name -split '[\\/]')[-1]; Real = $suite.Name; Status = $suite.Status; Reason = $suite.Reason; Failures = $suite.Failures; Log = $suite.Log; Cause = $suite.Cause }
    }
}

function Get-ValidationHeadline {
    $v = $script:Validation
    $issues = $v.Selection.Issues
    $name = if ($issues.Count) { "Issue$(if ($issues.Count -gt 1) { 's' }) $((Format-IssueNumbers $issues).Replace(' ', ', '))" } else { $v.Selection.Report }
    if ($name) { return (@("$($v.State)  $name") + @(Get-ValidationPlatforms | ForEach-Object { "$($_.Name) $($_.State)" })) -join ' | ' }
    $totals = Get-ValidationTotals
    $parts = @("$($v.State)  $($totals.passed)/$($totals.suites) suites")
    if ($totals.failures) { $parts += Format-Plural $totals.failures 'failure' }
    if ($totals.checks -and $v.State -eq 'PASS') { $parts += Format-Plural $totals.checks 'check' }
    $parts += Format-RunTime $v.Clock.Elapsed.TotalSeconds
    if ($v.Selection.Partial) { $parts += 'partial' }
    return $parts -join ' | '
}

function Format-Interpreter($Shell) { return '{0} | {1} | {2}' -f $Shell.Label, (@("$($Shell.Version) $($Shell.Edition)", $Shell.Architecture | Where-Object { $_ }) -join ' '), $Shell.Executable }

# Only what really ran: an interpreter that was merely found has no line here.
function Get-ValidationShellLines {
    $ran = @($script:Validation.Suites | Where-Object { $_.Interpreter -and $_.Started })
    foreach ($group in ($ran | Group-Object { Format-Interpreter $_.Interpreter })) {
        "  $($group.Name)"
        foreach ($suite in $group.Group) {
            $parts = @('{0:D3} {1}' -f $suite.Number, $suite.Title; $suite.Status; Format-ShortDuration $suite.Seconds; if ($null -ne $suite.ExitCode) { "exit code $($suite.ExitCode)" }; if ($suite.Checks) { "$($suite.Checks) checks" })
            "    $($parts -join ' | ')"
        }
    }
}

function Get-ValidationProofNote($Suite) {
    $proofs = Get-MutationCounts $Suite
    if ($proofs.Detected -ne $proofs.Expected) { "$($proofs.Detected) of $($proofs.Expected) counter-proofs detected" }
}

function Get-ValidationPlatformLines {
    foreach ($group in ($script:Validation.Suites | Where-Object { $_.Platform } | Group-Object Platform | Sort-Object { $_.Group[0].Number })) {
        ''
        "$($group.Name)"
        foreach ($suite in $group.Group) {
            $parts = @('{0:D3} {1}' -f $suite.Number, $suite.Name; $suite.Status; if ($suite.Started) { Format-ShortDuration $suite.Seconds }; if ($null -ne $suite.ExitCode) { "exit code $($suite.ExitCode)" }; if ($suite.Checks) { "$($suite.Checks) checks" }; Get-ValidationProofNote $suite)
            "  $($parts -join ' | ')$(Get-ValidationSuiteNote $suite)"
            foreach ($mutation in $suite.Mutations) { "      $($mutation.Outcome) $($mutation.Id) | $($mutation.Property) | expected: $($mutation.Expected) | observed: $($mutation.Observed)" }
        }
    }
}

# summary.txt, and with -Full the end of validation.log.
function Get-ValidationReport([switch]$Full) {
    $v = $script:Validation
    Get-ValidationHeadline
    ''
    "Run             $($v.Name) | $($v.Facts['Project']) $($v.Facts['Version']) | $($v.Facts['Commit'])"
    "Selection       $($v.Selection.Text) ($($v.Selection.Selected) of $($v.Selection.Available) suites)"
    'Started         {0:yyyy-MM-dd HH:mm:ss zzz}' -f $v.Started
    if ($v.Finished) { 'Finished        {0:yyyy-MM-dd HH:mm:ss zzz}' -f $v.Finished }
    $totals = Get-ValidationTotals
    'Suites          PASS {0} | FAIL {1} | TIMEOUT {2} | NOT BUILT {3} | INTERRUPTED {4} | NOT RUN {5}' -f $totals.passed, $totals.failed, $totals.timedOut, $totals.notBuilt, $totals.interrupted, $totals.notRun
    "Checks          $($totals.checks)"
    if ($totals.mutationsExpected) {
        $missed = @($v.Suites | ForEach-Object { $_.Mutations } | Where-Object { -not $_.Detected } | Group-Object Outcome | Sort-Object Name | ForEach-Object { " | $($_.Name) $($_.Count)" }) -join ''
        $copies = if ($totals.mutants -ne $totals.mutations) { " | $($totals.mutants) different mistakes" }
        "Mutations       $($totals.mutationsDetected) of $($totals.mutationsExpected) detected$missed$copies"
        if ($totals.mutationsDetected -ne $totals.mutationsExpected) {
            '                expected {0} | executed {1} | detected {2} | survived {3} | baseline failed {4} | not executed {5} | infrastructure failures {6}' -f $totals.mutationsExpected, $totals.mutationsExecuted, $totals.mutationsDetected, $totals.mutationsSurvived, $totals.mutationsBaselineFailed, $totals.mutationsNotExecuted, $totals.mutationsInfrastructure
        }
    }
    $issueLines = @(Get-ValidationIssueLines)
    if ($issueLines.Count) { ''; 'Issues'; $issueLines | ForEach-Object { "  $_" }; '' }
    if ($v.Stages.Count) { "Stages          $(@($v.Stages | ForEach-Object { '{0} {1}' -f $_.Name, (Format-ShortDuration $_.Seconds) }) -join ' | ')" }
    Get-ValidationPlatformLines
    $shellLines = @(Get-ValidationShellLines)
    if ($shellLines.Count) { ''; 'PowerShell suites'; $shellLines }
    $failures = @(Get-ValidationFailureList)
    if ($failures.Count) {
        ''
        'Failures'
        foreach ($failure in $failures) {
            "  $($failure.Status) $($failure.Real): $($failure.Reason)"
            foreach ($line in @($failure.Failures | Select-Object -First $(if ($Full) { 20 } else { 5 }))) {
                "      $($line.Text)$(if ($line.Count -gt 1) { "  (x$($line.Count))" })"
                if ($Full) { foreach ($context in $line.Context) { "          $($context.Trim())" } }
            }
            "      log: $($failure.Log)"
        }
    }
    $unbuilt = @($v.Suites | Where-Object { $_.Status -eq 'NOT BUILT' })
    if ($unbuilt.Count) { ''; "Not built       $(@($unbuilt | ForEach-Object { $_.Name }) -join ', ')" }
    $missing = @($v.Suites | Where-Object { $_.Cause -eq 'missing dependency' })
    if ($missing.Count) { ''; 'Missing dependencies'; foreach ($suite in $missing) { "  $($suite.Name): $($suite.Reason)" } }
    $stopped = @($v.Suites | Where-Object { $_.Status -eq 'INTERRUPTED' })
    if ($stopped.Count) { ''; "Interrupted     $(@($stopped | ForEach-Object { $_.Name }) -join ', ')" }
    $pending = @($v.Suites | Where-Object { $_.Status -eq 'NOT RUN' })
    if ($pending.Count -or $v.NotRun.Count) {
        ''
        'Not run'
        foreach ($suite in $pending) { "  $($suite.Name)$(if ($suite.Reason) { ": $($suite.Reason)" })" }
        foreach ($entry in $v.NotRun) { "  $($entry.Name): $($entry.Reason)" }
    }
    if ($v.Skipped.Count) { ''; "Skipped parts   $($v.Skipped.Count)"; foreach ($part in $v.Skipped) { "  $($part.Suite): $($part.Reason)" } }
    if ($v.Warnings.Count) {
        ''
        "Warnings        $($v.Warnings.Count)"
        foreach ($line in @($v.Warnings | Select-Object -First $(if ($Full) { 50 } else { 5 }))) { "  $line" }
    }
    foreach ($suite in @($v.Suites | Where-Object { $_.Report.Count })) { ''; "Report of $($suite.Name)"; $suite.Report | ForEach-Object { "  $_" } }
    if ($Full -and $v.Timing.Count) { ''; 'Timing'; $v.Timing }
    if (-not $Full) { ''; "Log             $($v.Log)" }
}

function Get-ValidationJson {
    $v = $script:Validation
    $time = { param($Value) if ($Value) { $Value.ToString('yyyy-MM-ddTHH:mm:sszzz', [cultureinfo]::InvariantCulture) } else { $null } }
    $environment = [ordered]@{}
    foreach ($name in $v.Facts.Keys) { if ("$($v.Facts[$name])" -and $name -notin 'Project', 'Version', 'Branch', 'Commit', 'Changes', 'Command') { $environment[$name.ToLowerInvariant() -replace ' ', '_'] = Protect-ValidationValue "$($v.Facts[$name])" } }
    $interpreter = { param($Shell) if ($Shell) { [ordered]@{ name = $Shell.Label; edition = $Shell.Edition; version = $Shell.Version; architecture = $Shell.Architecture; executable = (Protect-ValidationValue $Shell.Executable); home = (Protect-ValidationValue $Shell.Home) } } else { $null } }
    $body = [ordered]@{
        schema = 1; run = $v.Name; result = $v.State; exitCode = $(if ($v.State -eq 'RUNNING') { $null } else { Get-ValidationExitCode })
        project = "$($v.Facts['Project'])"; version = "$($v.Facts['Version'])"; branch = "$($v.Facts['Branch'])"; commit = "$($v.Facts['Commit'])"; changes = "$($v.Facts['Changes'])"
        started = (& $time $v.Started); finished = (& $time $v.Finished); seconds = [Math]::Round($v.Clock.Elapsed.TotalSeconds, 2)
        command = (Protect-ValidationValue "$($v.Facts['Command'])"); environment = $environment
        selection = [ordered]@{ kind = $v.Selection.Kind; filter = (Protect-ValidationValue $v.Selection.Filter); issue = $(if ($v.Selection.Issues.Count -eq 1) { $v.Selection.Issues[0] } else { $null }); issues = @($v.Selection.Issues); report = $(if ($v.Selection.Report) { $v.Selection.Report } else { $null })
                                selected = $v.Selection.Selected; available = $v.Selection.Available; partial = $v.Selection.Partial }
        totals = (Get-ValidationTotals)
        platforms = @(Get-ValidationPlatforms | ForEach-Object { [ordered]@{ name = $_.Name; result = $_.State } })
        issues = @(Get-ValidationIssues | ForEach-Object {
                [ordered]@{ number = $_.Number; result = $_.State; platforms = @($_.Platforms | ForEach-Object { [ordered]@{ name = $_.Name; result = $_.State } }); suites = @($_.Suites | ForEach-Object { $_.Number })
                            passed = $_.Passed; shared = $_.Shared; checks = $_.Checks; mutations = $_.Mutations; mutationsDetected = $_.Detected; mutationsExpected = $_.Expected } })
        stages = @($v.Stages | ForEach-Object { [ordered]@{ name = $_.Name; seconds = $_.Seconds } })
        suites = @($v.Suites | ForEach-Object {
                [ordered]@{ number = $_.Number; id = $_.Id; name = $_.Name; title = $_.Title; section = $_.Section; platform = $(if ($_.Platform) { $_.Platform } else { $null }); issues = @($_.Issues); interpreter = (& $interpreter $_.Interpreter); status = $_.Status; cause = $_.Cause; exitCode = $_.ExitCode
                            started = (& $time $_.Started); seconds = $_.Seconds; checks = $_.Checks; summary = $_.Summary; reason = $_.Reason
                            log = $(if ($_.Started) { $_.Log } else { $null }); skippedParts = @($_.Skipped); report = @($_.Report); mutationsExpected = (Get-MutationCounts $_).Expected
                            mutations = @($_.Mutations | ForEach-Object { [ordered]@{ id = $_.Id; property = $_.Property; expected = $_.Expected; observed = $_.Observed; outcome = $_.Outcome; detected = $_.Detected } }) } })
        failures = @(Get-ValidationFailureList | ForEach-Object {
                [ordered]@{ name = $_.Real; status = $_.Status; cause = $_.Cause; reason = $_.Reason; lines = @($_.Failures | ForEach-Object { $_.Text }); log = $_.Log } })
        skippedParts = @($v.Skipped | ForEach-Object { [ordered]@{ suite = $_.Suite; reason = $_.Reason } })
        notRun = @($v.NotRun | ForEach-Object { [ordered]@{ name = $_.Name; reason = $_.Reason } })
        warnings = @($v.Warnings)
        logs = [ordered]@{ validation = 'validation.log'; summary = 'summary.txt'; suites = 'suites' }
    }
    return ($body | ConvertTo-Json -Depth 6) + "`n"
}

function Get-ValidationExitCode { return $(if ($script:Validation.State -eq 'PASS') { 0 } else { 1 }) }

function Save-ValidationSummary {
    $v = $script:Validation
    if (-not $v.Directory) { return }
    try {
        $text = Protect-ValidationText ((Get-ValidationReport) -join "`n") $v.Protector
        Write-AtomicText (Join-Path $v.Directory 'summary.txt') (($text -replace "`n", [Environment]::NewLine) + [Environment]::NewLine)
        Write-AtomicText (Join-Path $v.Directory 'summary.json') (Get-ValidationJson)
    } catch { Set-ValidationWriteProblem $_ }
    $v.LastSave = $v.Clock.Elapsed.TotalSeconds
}

function Remove-ValidationCopy([string]$Root, [string]$Name) {
    $path = Join-Path $Root $Name
    if ($Name -notmatch '^latest\.(new|old)-\d+$' -or -not (Test-Path -LiteralPath $path -PathType Container)) { return }
    if ((Get-Item -LiteralPath $path -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) { return }
    Remove-Item -LiteralPath $path -Recurse -Force -ErrorAction SilentlyContinue
}

# latest\ is replaced as a whole and by one run at a time, so it never holds files of two runs. A reader that keeps one of its
# files open makes this fail, and latest\ then stays the earlier run.
function Publish-ValidationLatest([string]$Root, [string]$Directory, [int]$WaitSeconds = 10) {
    $latest = Join-Path $Root 'latest'
    $watch = [Diagnostics.Stopwatch]::StartNew()
    $lock = $null
    while (-not $lock) {
        try { $lock = New-Object IO.FileStream((Join-Path $Root 'latest.lock'), [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None, 1, [IO.FileOptions]::DeleteOnClose) }
        catch { if ($watch.Elapsed.TotalSeconds -ge $WaitSeconds) { throw 'another run is replacing it' }; Start-Sleep -Milliseconds 100 }
    }
    try {
        foreach ($left in [IO.Directory]::GetDirectories($Root, 'latest.*')) { Remove-ValidationCopy $Root ([IO.Path]::GetFileName($left)) }
        $new = Join-Path $Root "latest.new-$PID"
        $old = Join-Path $Root "latest.old-$PID"
        Copy-Item -LiteralPath $Directory -Destination $new -Recurse -ErrorAction Stop
        $moved = $false
        while ($true) {
            try {
                if (-not $moved -and [IO.Directory]::Exists($latest)) { [IO.Directory]::Move($latest, $old); $moved = $true }
                [IO.Directory]::Move($new, $latest)
                break
            } catch {
                if ($watch.Elapsed.TotalSeconds -lt $WaitSeconds) { Start-Sleep -Milliseconds 200; continue }
                if ($moved) { [IO.Directory]::Move($old, $latest) }
                throw
            }
        }
        Remove-ValidationCopy $Root "latest.old-$PID"
    } finally {
        Remove-ValidationCopy $Root "latest.new-$PID"
        $lock.Dispose()
    }
}

# Closes the run, also from a finally block after Ctrl+C. Returns the exit code.
function Complete-Validation([switch]$Interrupted, [string[]]$Timing = @()) {
    $v = $script:Validation
    if ($v.Current) { Complete-ValidationSuite $v.Current 'INTERRUPTED' ([datetime]::Now - $v.Current.Started).TotalSeconds $null @() 'the run was stopped before it ended' }
    Set-ValidationStage ''
    $v.Clock.Stop()
    $v.Finished = [datetime]::Now
    $v.Timing = @($Timing)
    $totals = Get-ValidationTotals
    $incomplete = $v.Selection.Registered -and $totals.passed -ne $totals.suites
    $v.State = if ($Interrupted) { 'INTERRUPTED' } elseif ($totals.failures -or $totals.notBuilt -or -not $totals.passed -or $incomplete) { 'FAIL' } else { 'PASS' }
    Write-ValidationText ("`n[{0:HH:mm:ss}] RESULT" -f $v.Finished) $false
    Write-ValidationText ((Get-ValidationReport -Full) -join "`n") $false
    try { if ($v.Writer) { $v.Writer.Dispose() } } catch { Set-ValidationWriteProblem $_ }
    $v.Writer = $null
    Save-ValidationSummary
    return Get-ValidationExitCode
}

# The last lines of the terminal, as text and colour.
function Get-ValidationFinalLines([int]$Width = 0, [string]$LatestProblem = '') {
    $v = $script:Validation
    if ($Width -le 0) { $Width = 300 }
    $line = { param($Text, $Color) [pscustomobject]@{ Text = (Limit-Text $Text $Width); Color = $Color } }
    $totals = Get-ValidationTotals
    $head = Get-ValidationHeadline
    while ($head.Length -gt $Width -and $head.Contains(' | ')) { $head = $head.Substring(0, $head.LastIndexOf(' | ')) }
    & $line $head $(switch ($v.State) { 'PASS' { 'Green' } 'INTERRUPTED' { 'Yellow' } default { 'Red' } })
    $failures = @(Get-ValidationFailureList)
    foreach ($failure in @($failures | Select-Object -First 3)) {
        & $line "Failed  $($failure.Name)" 'Red'
        & $line "Reason  $($failure.Reason)" 'Gray'
    }
    if ($failures.Count -gt 3) { & $line "+$($failures.Count - 3) more in the log" 'Red' }
    if ($v.State -eq 'FAIL' -and -not $failures.Count) { & $line 'Reason  no suite ran' 'Gray' }
    $stopped = @($v.Suites | Where-Object { $_.Status -eq 'INTERRUPTED' })
    if ($stopped.Count) { & $line "Stopped in  $($stopped[0].Title)" 'Yellow' }
    if ($totals.notBuilt) { & $line "Not built  $(Format-Plural $totals.notBuilt 'suite')" 'Yellow' }
    if ($totals.notRun) { & $line "Not run  $(Format-Plural $totals.notRun 'suite')" 'Yellow' }
    if ($totals.skippedParts) { & $line "Skipped parts  $($totals.skippedParts)" 'Yellow' }
    foreach ($text in Get-ValidationIssueLines) { & $line $text $(if ($text.StartsWith('PASS')) { 'Green' } else { 'Red' }) }
    if ($v.Selection.Registered) {
        $missing = @(if ($totals.mutationsSurvived) { "$($totals.mutationsSurvived) survived" }; if ($totals.mutationsBaselineFailed) { "$($totals.mutationsBaselineFailed) baseline failed" }; if ($totals.mutationsNotExecuted) { "$($totals.mutationsNotExecuted) not executed" }; if ($totals.mutationsInfrastructure) { "$($totals.mutationsInfrastructure) infrastructure" })
        & $line "Checks $(Format-Number $totals.checks) | Mutations $($totals.mutationsDetected)/$($totals.mutationsExpected)$(if ($missing.Count) { " ($($missing -join ', '))" })" 'Gray'
    }
    if ($v.WriteProblem) { & $line "Log incomplete  $(Protect-ValidationValue $v.WriteProblem)" 'Yellow' }
    elseif ($LatestProblem) { & $line "latest\ not updated  $(Protect-ValidationValue $LatestProblem)" 'Yellow' }
    $log = if ($v.Directory) { Join-Path $v.Directory 'validation.log' } else { '' }
    # Never shortened nor coloured: editors turn the plain path into a link.
    if ($log -and (Test-Path -LiteralPath $log)) { [pscustomobject]@{ Text = "Log: $log"; Color = '' } }
}
