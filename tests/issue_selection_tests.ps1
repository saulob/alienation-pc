# tools\test.ps1 -Issue and -Filter with a bug report: the registries on small files, then the script itself on a copied tree
# with its own registries, stand-in test programs, ninja and WSL. Everything lives in a temporary folder owned by this test: nothing is compiled, no
# distribution is started, and no game, window or network is used.
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'tools\_issues.ps1')
. (Join-Path $root 'tools\_validation.ps1')
. (Join-Path $PSScriptRoot 'support\test_temp_dir.ps1')

$clock = [Diagnostics.Stopwatch]::StartNew()
$script:checks = 0
$script:failures = 0
$script:current = 'none yet'
function Check([bool]$Passed, [string]$Name) {
    $script:checks++
    if (-not $Passed) {
        $script:failures++
        Write-Host "FAIL: $Name" -ForegroundColor Red
    }
}

$shell = (Get-Process -Id $PID).Path
$utf8 = New-Object Text.UTF8Encoding($false)
$fixture = New-TestTempDirectory 'aln-issue-tests' $root
$work = $fixture.Path

function Write-Text([string]$Path, [string]$Text) { [IO.File]::WriteAllText($Path, $Text, $utf8) }
function Read-Text([string]$Path) { if (Test-Path -LiteralPath $Path) { return [IO.File]::ReadAllText($Path) }; return '' }
# Why the full test runs would not run a registered suite on its platform; nothing when they do.
function Get-WiringProblem($Suite, [string]$Gate, [string]$Linux, [string]$Runner, [string]$CMake) {
    $target = $Suite.Target
    $arguments = @($Suite.Arguments)
    $tail = -join @($arguments | ForEach-Object { " $([regex]::Escape($_))" })
    if (Test-WorkerTarget $target) {
        if ((Test-Path -LiteralPath (Join-Path $root $target)) -and $Gate.Contains("'server\lobby (npm test)'") -and $Linux.Contains('"test/*.test.js"')) { return '' }
        return "$target is not a Worker test of both full test runs"
    }
    if ((Test-ScriptTarget $target) -or (Test-FileTarget $target)) {
        if (-not (Test-Path -LiteralPath (Join-Path $root $target) -PathType Leaf)) { return "$target does not exist" }
    }
    if (Test-ScriptTarget $target) {
        if ($Suite.Platform -ceq 'Windows' -and -not $arguments.Count -and $Gate.Contains("'$($target -replace '/', '\')'")) { return '' }
        return "$target is not a script of the Windows test run"
    }
    if (Test-PythonTarget $target) {
        if ($Suite.Platform -ceq 'Windows') {
            $declared = [regex]::Match($Gate, "(?m)^\s*Add-Suite \`$s 'python' '$([regex]::Escape(($target -replace '/', '\')))'[^\r\n]*")
            $given = [regex]::Match($declared.Value, 'Args = @\(([^)]*)\)').Groups[1].Value
            if ($declared.Success -and $given -ceq (@($arguments | ForEach-Object { "'$_'" }) -join ', ')) { return '' }
        } elseif (([regex]::Match($Linux, '(?m)^python_tests=\(([^)]*)\)').Groups[1].Value.Trim() -split '\s+') -ccontains $target) {
            if (-not $tail -and $Linux.Contains('for t in "${python_tests[@]}"; do suite ')) { return '' }
        } else {
            $word = if ($Linux -cmatch "(?m)^prompt_test=$([regex]::Escape($target))\r?$") { '\$prompt_test' } else { [regex]::Escape($target) }
            if ($Linux -cmatch "(?m)^\s*suite [^\r\n]*`"\`$root/$word`"$tail\r?$") { return '' }
        }
        return "$target is not run on $($Suite.Platform) with these arguments"
    }
    if (Test-FileTarget $target) {
        if ($Suite.Platform -cne 'Linux') { return "$target runs on Linux only" }
        if ($tail -or $Linux -cnotmatch "(?m)^\s*suite [^\r\n]*`"\`$root/$([regex]::Escape($target))`"") { return "$target is not run on Linux with these arguments" }
        if ($Runner -cnotmatch "(?m)^(?!\s*#)[^\r\n]*$([regex]::Escape($target))") { return "$target is not known to tools/test-linux-targets.sh" }
        return ''
    }
    $listed = if ($Suite.Platform -ceq 'Windows') { $Gate -match "(?:@\(|'(?:exe|hle)' )'$target'" } else { $Linux -match "[( ]$target[ )]" }
    if ($CMake.Contains("add_executable($target ") -and $listed) { return '' }
    return "$target is not a CMake target of the full test run on $($Suite.Platform)"
}

# What the histories of the scenarios lost or mixed. Each file of a concurrent one holds the seeds and at most its own run.
function Get-HistoryProblems([object[]]$Files, [string[]]$Runs, [string[]]$Seeds, [string[]]$Suites) {
    $keys = @($Files | ForEach-Object { $_.Runs } | Select-Object -Unique)
    $names = @($Files | ForEach-Object { $_.Suites } | Select-Object -Unique)
    $shared = @($Files | Where-Object { $_.Name -ceq 'timings' } | ForEach-Object { $_.Runs })
    $Runs | Where-Object { $keys -cnotcontains $_ } | ForEach-Object { "no history of $_" }
    $keys | Where-Object { $Runs -cnotcontains $_ } | ForEach-Object { "unexpected history of $_" }
    $Seeds | Where-Object { $shared -cnotcontains $_ } | ForEach-Object { "the shared file lost $_" }
    foreach ($file in $Files | Where-Object { $_.Name -cne 'timings' }) {
        $Seeds | Where-Object { @($file.Runs) -cnotcontains $_ } | ForEach-Object { "$($file.Name) lost the seeded $_" }
    }
    $Files | Where-Object { $_.Name -cne 'timings' -and @($_.Runs).Count -gt $Seeds.Count + 1 } | ForEach-Object { "$($_.Name) records more than its own run" }
    $Suites | Where-Object { $names -cnotcontains $_ } | ForEach-Object { "no history of suite $_" }
    $names | Where-Object { $_ -notmatch ' \((Windows|Linux)\)' -and $_ -cne 'aln-log-tests' } | ForEach-Object { "suite without a platform: $_" }
}

# Where an unexpected exception came from, in either PowerShell; the exception itself is thrown on.
function Get-FailureReport($Record, [string]$Scenario) {
    $at = $Record.InvocationInfo
    $frame = @("$($Record.ScriptStackTrace)" -split "\r?\n")[0]
    "UNEXPECTED $($Record.Exception.GetType().FullName): $($Record.Exception.Message)"
    "file $($at.ScriptName) | line $($at.ScriptLineNumber), column $($at.OffsetInLine) | function $($frame -replace '^\S+ (.*?), .*$', '$1')"
    "source $("$($at.Line)".Trim())"
    "last scenario $Scenario"
    "$($Record.ScriptStackTrace)"
}

function Get-RegistryProblem([string]$Json, [int]$Number = 26) {
    $file = Join-Path $work 'registry.json'
    Write-Text $file $Json
    try { $null = Get-RegisteredIssue $file $Number; return '' } catch { return $_.Exception.Message }
}

function Get-ReportProblem([string]$Json, [string]$Name = 'ALN-AAAAAA') {
    $file = Join-Path $work 'bugreports.json'
    Write-Text $file $Json
    try { $null = Get-RegisteredReport $file $Name; return '' } catch { return $_.Exception.Message }
}

function Get-SuiteNames($Suites) { return @($Suites | ForEach-Object { "$($_.Platform) $($_.Target) $($_.Arguments -join ' ')".Trim() }) }
function Get-NumbersProblem([string[]]$Values) { try { return "read as $(@(ConvertTo-IssueNumbers $Values) -join ' ')" } catch { return $_.Exception.Message } }

try {
    # --- the registry of this repository
    $registry = Join-Path $root 'tools\issues.json'
    $issue = Get-RegisteredIssue $registry 26
    $names = Get-SuiteNames $issue.Suites
    $targets = 'aln-issue26-shader-tests', 'aln-issue26-trace-tests', 'aln-spawn-loop-bound-tests --issue26', 'aln-gpu-crash-trace-tests --issue26'
    Check (($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $targets) { "$platform $target" } }) -join '|')) "issue 26 has exactly its suites, on both platforms: $($names -join '|')"
    Check (@($issue.Suites | ForEach-Object { $_.Mutations } | Measure-Object -Sum).Sum -eq 76) 'and 38 counter-proofs on each'
    $cmake = (Read-Text (Join-Path $root 'CMakeLists.txt')) + (Read-Text (Join-Path $root 'launcher\CMakeLists.txt')) + (Read-Text (Join-Path $root 'gpu\CMakeLists.txt'))
    $gate = Read-Text (Join-Path $root 'tools\test.ps1')
    $linux = Read-Text (Join-Path $root 'tools\build.sh')
    $mutants = Read-Text (Join-Path $root 'tests\issue26_mutants.cmake')
    foreach ($number in (Read-IssueRegistry $registry).Keys) {
        foreach ($target in @((Get-RegisteredIssue $registry $number).Suites | ForEach-Object { $_.Target } | Select-Object -Unique)) {
            if ($target -like 'server/*') {
                Check ((Test-Path -LiteralPath (Join-Path $root $target)) -and $gate.Contains("'server\lobby (npm test)'") -and $linux.Contains('"test/*.test.js"')) "issue #${number}: $target is a Worker test of both full test runs"
                continue
            }
            Check ($cmake.Contains("add_executable($target ") -and $gate -match "(?:@\(|'exe' )'$target'" -and $linux -match "[( ]$target[ )]") "issue #${number}: $target is a CMake target of both full test runs"
        }
    }
    Check ([regex]::Matches($mutants, '(?m)^    mutant\(').Count -eq 38) 'as many counter-proofs as the generator writes'

    $issue = Get-RegisteredIssue $registry 5
    $names = Get-SuiteNames $issue.Suites
    $targets = 'aln-issue5-frame-pacing-tests', 'aln-frame-pacing-tests --issue5', 'aln-present-tests --issue5', 'aln-stepper-diag-tests'
    Check (($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $targets) { "$platform $target" } }) -join '|')) "issue 5 has exactly its suites, on both platforms: $($names -join '|')"
    $written = [regex]::Matches((Read-Text (Join-Path $root 'tests\issue5_mutants.cmake')), '(?m)^mutant\(').Count
    $proofs = [regex]::Matches((Read-Text (Join-Path $root 'tests\issue5_frame_pacing_tests.cpp')), '(?ms)^const CounterProof Proofs\[\] = \{\n(.*?)^\};')[0].Groups[1].Value
    Check ($issue.Suites[0].Mutations -eq $written -and [regex]::Matches($proofs, '(?m)^    \{"').Count -eq $written) "with as many counter-proofs as the generator writes: $written"
    foreach ($suite in 'frame_pacing_tests.cpp', 'present_tests.cpp') { Check ((Read-Text (Join-Path $root "tests\$suite")).Contains('"--issue5"')) "$suite takes the selector" }
    $names = Get-SuiteNames (Get-RegisteredIssues $registry 5, 13).Suites
    Check ($names.Count -eq 14 -and @($names | Select-Object -Unique).Count -eq 14) "with issue 13, the suites of both: $($names -join '|')"

    $issue = Get-RegisteredIssue $registry 27
    $names = Get-SuiteNames $issue.Suites
    $targets = 'aln-issue27-game-install-tests', 'aln-game-install-tests --issue27', 'aln-paths-tests', 'aln-recomplauncher-tests --issue27'
    Check (($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $targets) { "$platform $target" } }) -join '|')) "issue 27 has exactly its suites, on both platforms: $($names -join '|')"
    $written = (Read-Text (Join-Path $root 'tests\issue27_mutants.cmake')) -split '(?m)^(?:if\(LINUX\)|else\(\))' | ForEach-Object { [regex]::Matches($_, '(?m)^ *installer_mutant\([a-z]').Count }
    $tables = foreach ($table in 'Proofs', 'PlatformProofs') { [regex]::Match((Read-Text (Join-Path $root 'tests\issue27_game_install_tests.cpp')), "(?ms)^const CounterProof $table\[\] = \{\n(.*?)^\};").Groups[1].Value }
    $windows_proofs, $linux_proofs = $tables[1] -split '(?m)^#else$'
    $proofs = foreach ($table in $tables[0], $linux_proofs, $windows_proofs) { [regex]::Matches($table, '(?m)^    \{"').Count }
    $registered = @($issue.Suites | Where-Object { $_.Target -eq 'aln-issue27-game-install-tests' } | ForEach-Object { $_.Mutations })
    Check (($registered -join ' ') -eq "$($written[0] + $written[2]) $($written[0] + $written[1])" -and ($proofs -join ' ') -eq ($written -join ' ')) "with as many counter-proofs as the generator writes: $($written -join ', ') for both, Linux and Windows"
    foreach ($suite in 'game_install_tests.cpp', 'recomplauncher_tests.cpp') { Check ((Read-Text (Join-Path $root "tests\$suite")).Contains('"--issue27"')) "$suite takes the selector" }
    $names = Get-SuiteNames (Get-RegisteredIssues $registry 27, 5, 27).Suites
    Check ($names.Count -eq 16 -and @($names | Select-Object -Unique).Count -eq 16) "with issue 5, the suites of both, each once: $($names -join '|')"

    $issue = Get-RegisteredIssue $registry 13
    $names = Get-SuiteNames $issue.Suites
    $targets = 'aln-issue13-memory-coherence-tests', 'aln-issue13-readback-tests', 'aln-issue13-performance-tests'
    Check (($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $targets) { "$platform $target" } }) -join '|')) "issue 13 has exactly its suites, on both platforms: $($names -join '|')"
    $written = @{}
    foreach ($part in ((Read-Text (Join-Path $root 'tests\issue13_mutants.cmake')) -split '(?m)^(?:else)?if\(KIND STREQUAL ' | Select-Object -Skip 1)) { $written[($part -split '"')[1]] = [regex]::Matches($part, '(?m)^    mutant\(').Count }
    foreach ($place in 0..2) {
        $kind = 'coherence', 'readback', 'performance' | Select-Object -Index $place
        $proofs = [regex]::Matches((Read-Text (Join-Path $root "tests\$($targets[$place] -replace '^aln-' -replace '-', '_').cpp")), '(?ms)^const CounterProof Proofs\[\] = \{\n(.*?)^\};')[0].Groups[1].Value
        Check ($issue.Suites[$place].Mutations -eq $written[$kind] -and [regex]::Matches($proofs, '(?m)^    \{"').Count -eq $written[$kind]) "$($targets[$place]) notices as many counter-proofs as the generator writes: $($written[$kind])"
    }

    # --- the particle effect issues, alone and together
    $own = @{ 25 = 'aln-issue25-particle-lifetime-tests'; 11 = 'aln-issue11-pickup-residue-tests'; 23 = 'aln-issue23-transient-lighting-tests' }
    $common = 'aln-particle-effects-common-tests', 'aln-issue26-shader-tests --list-ends'
    $effects = Read-Text (Join-Path $root 'tests\particle_effects_mutants.cmake')
    $written = @{}
    foreach ($part in ($effects -split '(?m)^(?:else)?if\(KIND STREQUAL ' | Select-Object -Skip 1)) { $written[($part -split '"')[1]] = [regex]::Matches($part, '(?m)^    mutant\(').Count }
    $union = @()
    foreach ($number in 25, 11, 23) {
        $issue = Get-RegisteredIssue $registry $number
        $names = Get-SuiteNames $issue.Suites
        $union += $names
        Check (($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in @($own[$number]) + $common) { "$platform $target" } }) -join '|')) "issue $number has its own suite and the shared ones, on both platforms, and no other: $($names -join '|')"
        Check ($issue.Suites[0].Mutations -eq $written["issue$number"] -and $issue.Suites[1].Mutations -eq $written['common'] -and $issue.GameBuilds.Count -eq 3) "with as many counter-proofs as their generator writes, on the three builds: $($issue.Suites[0].Mutations) and $($issue.Suites[1].Mutations)"
    }
    $ends = [regex]::Matches((Read-Text (Join-Path $root 'tests\issue26_shader_tests.cpp')), '(?m)^    \{\{"[a-z-]+", (?:GroupCount|WholeGroup|SpirvOrder),').Count
    $uploads = [regex]::Matches(($mutants -split 'KIND STREQUAL "dma"')[1], '(?m)^    mutant\(').Count
    Check ($ends + $uploads -eq (Get-RegisteredIssue $registry 25).Suites[2].Mutations) "and the list ends with theirs: $ends and $uploads"
    $orders = @(foreach ($typed in '25,11,23', '11,23,25', '25,25,11,23', '23, 25, 11') {
            $together = Get-RegisteredIssues $registry (ConvertTo-IssueNumbers $typed)
            (@($together.Suites | ForEach-Object { "$($_.Platform) $($_.Target) $($_.Arguments -join ' ') $($_.Mutations) $($_.Issues -join '+')" }) -join '|')
        })
    Check (@($orders | Select-Object -Unique).Count -eq 1) "the order and repeated numbers change nothing: $($orders -join "`n")"
    $names = Get-SuiteNames $together.Suites
    Check ($names.Count -eq 10 -and (@($names | Sort-Object) -join '|') -eq (@($union | Sort-Object -Unique) -join '|')) "together they are the union, each suite once: $($names -join '|')"
    Check (@($together.Suites | Where-Object { ($_.Issues -join ' ') -eq '11 23 25' }).Count -eq 4 -and @($together.Suites | Where-Object { $_.Issues.Count -eq 1 }).Count -eq 6) 'the shared suites belong to all three, the others to one'
    $names = Get-SuiteNames (Get-RegisteredIssues $registry 25, 26).Suites
    Check ($names -contains 'Windows aln-issue26-shader-tests' -and $names -contains 'Windows aln-issue26-shader-tests --list-ends' -and $names.Count -eq 14) "one program with other arguments is another suite: $($names -join '|')"

    # --- the bug reports, alone and together
    $reports = Join-Path $root 'tools\bugreports.json'
    $rows = { param($suites) @($suites | ForEach-Object { "$($_.Platform) $($_.Target) $($_.Arguments -join ' ') $($_.Mutations) $($_.MinChecks)" }) -join '|' }
    $expected = & $rows (Get-RegisteredIssue $registry 27).Suites
    Check ((& $rows (Get-RegisteredIssue $registry 31).Suites) -eq $expected -and (& $rows (Get-RegisteredReport $reports 'pr32').Suites) -eq $expected) "PR32 and issue 31 run exactly the suites of issue 27: $expected"
    $facts = Read-Text (Join-Path $root 'tests\bugreports01_reports.h')
    $shaders = Read-Text (Join-Path $root 'tests\bugreports01_shader_tests.cpp')
    $generator = Read-Text (Join-Path $root 'tests\bugreports01_mutants.cmake')
    $written = @{}
    foreach ($part in ($generator -split '(?m)^(?:else)?if\(KIND STREQUAL ' | Select-Object -Skip 1)) { $written[($part -split '"')[1]] = [regex]::Matches($part, '(?m)^    mutant\(').Count }
    $families = @([regex]::Matches($shaders, '(?m)Family::(\w+)\},$') | ForEach-Object { $_.Groups[1].Value })
    $suspects = @([regex]::Matches($shaders, '(?m)^        \{(0x[0-9a-f]{8}), "[^"]+", Family::(\w+),') | ForEach-Object { [pscustomobject]@{ Hash = $_.Groups[1].Value; Family = $_.Groups[2].Value } })
    Check ($families.Count -eq $written['spawn'] -and $suspects.Count -eq 7 -and $written['copy'] -eq 1 -and $written['trace'] -eq 2 -and $written['wait'] -eq 1) "every counter-proof the generator writes has its check: $($families.Count), $($suspects.Count) shaders"
    $lot = Get-RegisteredReport $reports 'bugreports01'
    $names = Get-SuiteNames $lot.Suites
    $targets = 'aln-bugreports01-shader-tests', 'aln-bugreports01-trace-tests', 'aln-spawn-loop-bound-tests --bugreports01', 'aln-device-lost-tests'
    Check ($lot.Name -ceq 'BugReports01' -and $lot.GameBuilds.Count -eq 3 -and ($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $targets) { "$platform $target" } }) -join '|')) "BugReports01 has exactly its suites, on both platforms: $($names -join '|')"
    $hashes = [regex]::Matches($shaders, 'CheckMutant\(\{"hashes-of-106-').Count
    Check ($hashes -eq 1 -and $lot.Suites[0].Mutations -eq $written['spawn'] + $written['copy'] + $hashes -and $lot.Suites[1].Mutations -eq $written['trace'] + $written['wait']) "with as many counter-proofs as the generator writes: $($lot.Suites[0].Mutations) and $($lot.Suites[1].Mutations)"
    $tickets = @([regex]::Matches($facts, '(?m)^    \{"(ALN-[A-Z0-9]{6})", (\d+), ') | ForEach-Object { $_.Groups[1].Value })
    $second = 'ALN-93LGF5', 'ALN-F7ALZY', 'ALN-SWWCCQ', 'ALN-DWGVBQ', 'ALN-YYXTWD'
    $third = 'ALN-NSELDD', 'ALN-C7FG6B', 'ALN-39TDJL', 'ALN-5SDHA5'
    $known = @((Read-ReportRegistry $reports).Keys | Where-Object { $_ -notin (@('BugReports01', 'BugReports02', 'BugReports03', 'BugReports04', 'BugReports05', 'BugReports06', 'BugReports07', 'ALN-B2J5JN', 'ALN-M6M8EG', 'ALN-Q9NHM3-XP', 'Wave64Ballot', 'WorkerFinal', 'ParticleLoopHardening', 'PR30ParticleMemory', 'PR29MouseAiming', 'CharacterIntegrityRecovery', 'CharacterIntegrityAmnesty', 'GameBuildParity', 'LeagueBuildParity', 'PR32', 'Post030Review', 'Release040', 'Release040Parity', 'Release040FinalReview', 'Release040LinuxFix', 'Release040AppImageFix', 'Release040Security') + $second + $third) } | Sort-Object)
    Check ($tickets.Count -eq 6 -and ($known -join '|') -eq (@($tickets | Sort-Object) -join '|')) "each report of the lot has a selection of its own: $($known -join ', ')"
    foreach ($ticket in $tickets) {
        $listed = @([regex]::Matches($facts, "(?ms)^inline constexpr u32 Listed_$($ticket.Substring(4))_\d+\[\] = \{(.*?)^\};") | ForEach-Object { $_.Groups[1].Value }) -join ''
        $here = @($suspects | Where-Object { $listed.Contains($_.Hash) })
        $expected = @($families | Where-Object { $_ -eq 'Store' -or @($here | ForEach-Object { $_.Family }) -contains $_ }).Count + $(if ($listed.Contains('0x75b5dfe2')) { $written['copy'] } else { 0 })
        $between = if ([regex]::Match($facts, "(?ms)^inline constexpr Tick Ticks_$($ticket.Substring(4))\[\] = \{(.*?)^\};").Groups[1].Value.Trim().Split("`n").Count -gt 4) { 1 } else { 0 }
        $alone = Get-RegisteredReport $reports $ticket.ToLowerInvariant()
        $names = Get-SuiteNames $alone.Suites
        $own = @($alone.Suites | Where-Object { $_.Target -like 'aln-bugreports01-*' })
        Check (((Get-SuiteNames $own) -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in 'aln-bugreports01-shader-tests', 'aln-bugreports01-trace-tests') { "$platform $target --report $ticket" } }) -join '|')) "$ticket runs its own part of them: $((Get-SuiteNames $own) -join '|')"
        Check ($ticket -eq 'ALN-92UYZJ' -or $names.Count -eq $own.Count) "$ticket runs nothing else: $($names -join '|')"
        Check ($own[0].Mutations -eq $expected -and $own[1].Mutations -eq $written['wait'] + $between) "with the counter-proofs of the shaders it lists: $($own[0].Mutations) of $expected, $($own[1].Mutations)"
    }
    $registeredSuites = @((Read-ReportRegistry $reports).Keys | ForEach-Object { (Get-RegisteredReport $reports $_).Suites })
    $runner = Read-Text (Join-Path $root 'tools\test-linux-targets.sh')
    foreach ($group in $registeredSuites | Group-Object Target -CaseSensitive) {
        $problems = @($group.Group | ForEach-Object { Get-WiringProblem $_ $gate $linux $runner $cmake } | Where-Object { $_ } | Select-Object -Unique)
        Check ($problems.Count -eq 0) "bug reports: $($group.Name) is run by the full test runs: $($problems -join '; ')"
    }
    $row = { param($Platform, $Target, $Arguments) [pscustomobject]@{ Platform = $Platform; Target = $Target; Arguments = @($Arguments | Where-Object { $_ }) } }
    $unwired = @(
        @((& $row 'Linux' 'tests/no_such_tests.py'), $gate, $linux, $runner, '*does not exist'),
        @((& $row 'Windows' 'tests/no_such_tests.ps1'), $gate, $linux, $runner, '*does not exist'),
        @((& $row 'Linux' 'server/lobby/test/no_such.test.js'), $gate, $linux, $runner, '*not a Worker test*'),
        @((& $row 'Windows' 'aln-no-such-tests'), $gate, $linux, $runner, '*not a CMake target*'),
        @((& $row 'Linux' 'tests/game_profile_tests.py'), $gate, $linux.Replace('tests/game_profile_tests.py ', ''), $runner, '*not run on Linux*'),
        @((& $row 'Linux' 'tests/game_profile_tests.py' '--other'), $gate, $linux, $runner, '*not run on Linux*'),
        @((& $row 'Windows' 'tests/release_config_tests.py'), $gate.Replace("Add-Suite `$s 'python' 'tests\release_config_tests.py'", '# left out'), $linux, $runner, '*not run on Windows*'),
        @((& $row 'Linux' 'tools/prompts/verify_prompts.py'), $gate, $linux, $runner, '*not run on Linux*'),
        @((& $row 'Windows' 'tools/prompts/verify_prompts.py'), $gate, $linux, $runner, '*not run on Windows*'),
        @((& $row 'Linux' 'scripts/feature_parity.py'), $gate, $linux, $runner, '*not run on Linux*'),
        @((& $row 'Linux' 'tests/ubuntubuild_tests.sh'), $gate, $linux.Replace('suite tests/ubuntubuild_tests.sh', '# suite tests/ubuntubuild_tests.sh'), $runner, '*not run on Linux*'),
        @((& $row 'Windows' 'tests/ubuntubuild_tests.sh'), $gate, $linux, $runner, '*runs on Linux only'),
        @((& $row 'Linux' 'tests/worker_do_migration_tests.mjs'), $gate, $linux, $runner.Replace('tests/worker_do_migration_tests.mjs', 'tests/other.mjs'), '*not known to*'))
    foreach ($case in $unwired) {
        $problem = Get-WiringProblem $case[0] $case[1] $case[2] $case[3] $cmake
        Check ($problem -like $case[4]) "a suite no full run runs is named: $($case[0].Target) ($($case[0].Platform)): '$problem'"
    }
    $refused = @(@('{ "target": "tests/made_tests.txt" }', '*is not a test target'), @('{ "target": "tests/other_tests.sh" }', '*is not a test target'),
        @('{ "target": "tests/ubuntubuild_tests.sh", "platforms": ["Windows"] }', '*runs on Linux only'))
    foreach ($case in $refused) {
        $said = Get-RegistryProblem "{ `"issues`": [ { `"number`": 26, `"suites`": [ $($case[0]) ] } ] }"
        Check ($said -like $case[1]) "and a registration that cannot run is refused: $($case[0]): $said"
    }
    Check ((Read-Text (Join-Path $root 'tests\spawn_loop_bound_tests.cpp')).Contains('"--bugreports01"') -and $shaders.Contains('"--first-mission"')) 'their programs take the selectors'
    # --- the second lot: effects that stay or end too soon, and enemies out of sight
    $written = @{}
    foreach ($part in ($effects -split '(?m)^(?:else)?if\(KIND STREQUAL ' | Select-Object -Skip 1)) { $written[($part -split '"')[1]] = [regex]::Matches($part, '(?m)^    mutant\(').Count }
    $sources = @{ 'aln-bugreports02-effects-tests' = Read-Text (Join-Path $root 'tests\bugreports02_effect_tests.cpp'); 'aln-bugreports02-phasing-tests' = Read-Text (Join-Path $root 'tests\bugreports02_phasing_tests.cpp') }
    $proofs = @(foreach ($target in $sources.Keys) {
            foreach ($table in 'EffectProof EffectProofs', 'MetadataProof MetadataProofs', 'ScriptProof Proofs') {
                $rows = [regex]::Match(($sources[$target] -replace "`r"), "(?ms)^const $table\[\] = \{\n(.*?)^\};").Groups[1].Value
                foreach ($row in [regex]::Matches($rows, '(?ms)^    \{\{+"([a-z0-9-]+)", (.*?)\},\n(?=    \{|\z)')) {
                    $part = if ($table -like 'Metadata*') { 'AlarmsAndSmoke' } else { [regex]::Match($row.Groups[2].Value, '\b(Items|Growth|AlarmsAndSmoke|Unseen|Vanishing)\b').Value }
                    [pscustomobject]@{ Target = $target; Kind = $table; Id = $row.Groups[1].Value; Part = $part }
                }
            }
        })
    $group = Get-RegisteredReport $reports 'bugreports02'
    $names = Get-SuiteNames $group.Suites
    $targets = 'aln-bugreports02-effects-tests', 'aln-bugreports02-phasing-tests', 'aln-issue11-pickup-residue-tests', 'aln-issue23-transient-lighting-tests', 'aln-issue25-particle-lifetime-tests', 'aln-particle-effects-common-tests', 'aln-issue13-memory-coherence-tests'
    Check ($group.Name -ceq 'BugReports02' -and $group.GameBuilds.Count -eq 3 -and ($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $targets) { "$platform $target" } }) -join '|')) "BugReports02 has exactly its suites, on both platforms: $($names -join '|')"
    foreach ($place in 0, 1) { Check ($group.Suites[$place].Mutations -gt 0 -and $group.Suites[$place].Mutations -eq @($proofs | Where-Object { $_.Target -eq $targets[$place] }).Count) "$($targets[$place]) counts each of its counter-proofs: $($group.Suites[$place].Mutations)" }
    foreach ($table in @{ 'EffectProof EffectProofs' = 'bugreports02'; 'MetadataProof MetadataProofs' = 'metadata' }.GetEnumerator()) { Check (@($proofs | Where-Object { $_.Kind -eq $table.Key } | ForEach-Object { $_.Id } | Sort-Object -Unique).Count -eq $written[$table.Value]) "each changed copy of '$($table.Value)' has a check: $($written[$table.Value])" }
    $parts = @{ 'ALN-93LGF5' = 'Items'; 'ALN-F7ALZY' = 'Growth'; 'ALN-SWWCCQ' = 'AlarmsAndSmoke'; 'ALN-DWGVBQ' = 'Unseen'; 'ALN-YYXTWD' = 'Vanishing' }
    $union = @()
    foreach ($ticket in $second) {
        $alone = Get-RegisteredReport $reports $ticket.ToLowerInvariant()
        $own = @($alone.Suites | Where-Object { $sources.ContainsKey($_.Target) })
        $expected = @($proofs | Where-Object { $_.Part -eq $parts[$ticket] }).Count
        Check ($alone.Name -ceq $ticket -and $own.Count -eq 2 -and @($own | Where-Object { ($_.Arguments -join ' ') -cne "--report $ticket" -or $_.Mutations -ne $expected -or -not $sources[$_.Target].Contains('{"' + $ticket + '", ' + $parts[$ticket] + '}') }).Count -eq 0) "$ticket runs its own part of one suite with its $expected counter-proofs: $((Get-SuiteNames $own) -join '|')"
        $union += @($alone.Suites | ForEach-Object { "$($_.Platform) $($_.Target)" })
    }
    Check ((@($union | Sort-Object -Unique) -join '|') -eq (@($names | Sort-Object) -join '|')) 'and the lot is the union of the five, each suite once'
    foreach ($ticket in 'ALN-DWGVBQ', 'ALN-YYXTWD') { Check (@(Get-SuiteNames (Get-RegisteredReport $reports $ticket).Suites).Count -eq 2) "$ticket, about enemies, runs no particle suite" }

    # --- the third lot: speed and stutter
    $source = (Read-Text (Join-Path $root 'tests\bugreports03_performance_tests.cpp')) -replace "`r"
    $written = @([regex]::Matches((Read-Text (Join-Path $root 'tests\bugreports03_mutants.cmake')), '(?m)^mutant\(([a-z-]+)') | ForEach-Object { $_.Groups[1].Value })
    $rows = @([regex]::Matches([regex]::Match($source, '(?ms)^const Proof Proofs\[\] = \{\n(.*?)^\};').Groups[1].Value, '(?m)^    \{\{"([a-z0-9-]+)", .*\}, (\w+)\},$') | ForEach-Object { [pscustomobject]@{ Id = $_.Groups[1].Value; Part = $_.Groups[2].Value } })
    $speed = Get-RegisteredReport $reports 'bugreports03'
    $names = Get-SuiteNames $speed.Suites
    $targets = 'aln-bugreports03-performance-tests', 'aln-issue13-performance-tests', 'aln-present-tests --issue5', 'aln-incident-tests --performance-report'
    Check ($speed.Name -ceq 'BugReports03' -and $speed.GameBuilds.Count -eq 3 -and ($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $targets) { "$platform $target" } }) -join '|')) "BugReports03 has exactly its suites, on both platforms: $($names -join '|')"
    Check ($written.Count -eq 13 -and (@($rows.Id | Sort-Object -Unique) -join '|') -eq (@($written | Sort-Object) -join '|') -and $speed.Suites[0].Mutations -eq $rows.Count) "each of the $($written.Count) changed copies has a check, and the registry counts every check once: $($speed.Suites[0].Mutations) of $($rows.Count)"
    $union = @()
    foreach ($ticket in $third) {
        $part = [regex]::Match($source, "(?m)^    \{`"$ticket`", (\w+)\},$").Groups[1].Value
        $alone = Get-RegisteredReport $reports $ticket.ToLowerInvariant()
        $expected = @($rows | Where-Object { $_.Part -eq $part }).Count
        Check ($alone.Name -ceq $ticket -and $part -and $expected -gt 0 -and ($alone.Suites[0].Arguments -join ' ') -ceq "--report $ticket" -and $alone.Suites[0].Mutations -eq $expected) "$ticket runs its own part with its $expected counter-proofs: $((Get-SuiteNames $alone.Suites) -join '|')"
        $union += @($alone.Suites | ForEach-Object { "$($_.Platform) $($_.Target)" })
    }
    Check ((@($union | Sort-Object -Unique) -join '|') -eq (@($speed.Suites | ForEach-Object { "$($_.Platform) $($_.Target)" } | Sort-Object) -join '|')) 'and the lot is the union of the four, each suite once'
    foreach ($file in @{ 'present_tests.cpp' = '"--issue5"'; 'incident_tests.cpp' = '"--performance-report"' }.GetEnumerator()) { Check ((Read-Text (Join-Path $root "tests\$($file.Key)")).Contains($file.Value)) "$($file.Key) takes the selector" }

    # --- the fourth lot: the XP of finished missions in the leagues
    $league = Get-RegisteredReport $reports 'bugreports04'
    $names = Get-SuiteNames $league.Suites
    $targets = 'server/lobby/test/bugreports04.test.js', 'aln-bugreports04-xp-tests', 'aln-incident-tests --mission-totals'
    Check ($league.Name -ceq 'BugReports04' -and $league.GameBuilds.Count -eq 3 -and ($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $targets) { "$platform $target" } }) -join '|')) "BugReports04 has exactly its suites, on both platforms: $($names -join '|')"
    $kinds = @($league.Suites | ForEach-Object { Get-RegisteredKind $_ }) -join ' '
    Check ($kinds -ceq 'node hle exe linux-node linux linux' -and @($league.Suites | Where-Object { $_.Lobby } | ForEach-Object { $_.Target } | Select-Object -Unique) -eq 'aln-bugreports04-xp-tests') "Node.js runs the Worker's, and the one that signs in gets a lobby of its own: $kinds"
    $source = (Read-Text (Join-Path $root 'tests\bugreports04_xp_tests.cpp')) -replace "`r"
    $written = @([regex]::Matches((Read-Text (Join-Path $root 'tests\bugreports04_mutants.cmake')), '(?m)^mutant\(([a-z-]+)') | ForEach-Object { $_.Groups[1].Value })
    $rows = @([regex]::Matches([regex]::Match($source, '(?ms)^constexpr CounterProof Proofs\[\] = \{\n(.*?)^\};').Groups[1].Value, '(?m)^    \{"([a-z-]+)", ') | ForEach-Object { $_.Groups[1].Value })
    Check ($written.Count -gt 0 -and ($rows -join '|') -eq ($written -join '|') -and $league.Suites[1].Mutations -eq $rows.Count) "each of the $($written.Count) changed copies has its check: $($league.Suites[1].Mutations) of $($rows.Count)"
    $worker = (Read-Text (Join-Path $root 'server\lobby\test\bugreports04.test.js')) -replace "`r"
    $rows = [regex]::Matches([regex]::Match($worker, '(?ms)^const MUTANTS = \[\n(.*?)^\];').Groups[1].Value, "(?m)^  \{ id: '").Count
    Check ($rows -gt 0 -and $league.Suites[0].Mutations -eq $rows) "and so has every changed copy of the Worker: $($league.Suites[0].Mutations) of $rows"
    $alone = Get-RegisteredReport $reports 'aln-q9nhm3-xp'
    Check ($alone.Name -ceq 'ALN-Q9NHM3-XP' -and ((Get-SuiteNames $alone.Suites) -join '|') -eq ($names -join '|') -and (@($alone.Suites.Mutations) -join ' ') -eq (@($league.Suites.Mutations) -join ' ')) "ALN-Q9NHM3-XP is that lot: $((Get-SuiteNames $alone.Suites) -join '|')"
    Check (@((Get-RegisteredReport $reports 'ALN-Q9NHM3').Suites | Where-Object { $_.Target -notlike 'aln-bugreports01-*' }).Count -eq 0) 'ALN-Q9NHM3 stays the crash of the same report'
    Check ((Read-Text (Join-Path $root 'tests\incident_tests.cpp')).Contains('"--mission-totals"')) 'the bug report test takes the selector'
    $entry = Read-Text (Join-Path $root 'tools\test-linux-targets.sh')
    foreach ($mode in 'lobby', 'node') { Check ($entry -match "(?m)^    $mode\)" -and (Read-Text (Join-Path $root 'tools\_linux_tests.ps1')).Contains("'$mode'")) "both ends of the Linux run know '$mode'" }

    # --- the Worker before a deploy
    $final = Get-RegisteredReport $reports 'workerfinal'
    $names = Get-SuiteNames $final.Suites
    $targets = 'server/lobby/test', 'server/lobby/test/bugreports04.test.js', 'server/lobby/test/worker_final.test.js', 'server/lobby/test/country_totals.test.js', 'aln-bugreports04-xp-tests', 'aln-online-hle-tests', 'aln-unx-tests', 'aln-score-tests', 'aln-rankings-tests', 'aln-incident-tests --mission-totals'
    Check ($final.Name -ceq 'WorkerFinal' -and $final.GameBuilds.Count -eq 3 -and ($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $targets) { "$platform $target" } }) -join '|')) "WorkerFinal has exactly its suites, on both platforms: $($names -join '|')"
    $kinds = @($final.Suites | ForEach-Object { Get-RegisteredKind $_ }) -join ' '
    Check ($kinds -ceq 'node node node node hle hle exe exe exe exe linux-node linux-node linux-node linux-node linux linux linux linux linux linux') "Node.js runs all tests of the Worker as well as one file: $kinds"
    Check ($final.Suites[0].MinTests -ge 791 -and $gate.Contains('$suite.Options[''MinTests'']') -and $entry.Contains('server/lobby/test ]]')) 'and fewer tests than there were are no pass'
    $lost = @(foreach ($suite in $league.Suites) { if (-not @($final.Suites | Where-Object { $_.Platform -eq $suite.Platform -and $_.Target -eq $suite.Target -and $_.Mutations -ge $suite.Mutations -and $_.MinChecks -ge $suite.MinChecks }).Count) { "$($suite.Platform) $($suite.Target)" } })
    Check ($lost.Count -eq 0) "it has all of BugReports04: $($lost -join ', ')"
    foreach ($suite in $final.Suites[2..3]) {
        $worker = (Read-Text (Join-Path $root $suite.Target)) -replace "`r"
        $rows = [regex]::Matches([regex]::Match($worker, '(?ms)^const MUTANTS = \[\n(.*?)^\];').Groups[1].Value, "(?m)^  \{ id: '").Count
        Check ($rows -gt 0 -and $suite.Mutations -eq $rows) "with every changed copy of the Worker in $($suite.Target): $($suite.Mutations) of $rows"
    }
    foreach ($wrong in 'server/lobby', 'server/lobby/test/', 'server/lobby/test/support', 'server/lobby/src') { Check (-not (Test-WorkerTarget $wrong)) "'$wrong' is no test of the Worker" }

    # --- the fifth lot: a mission on LEGEND that ended with a lost device
    $legend = Get-RegisteredReport $reports 'bugreports05'
    $names = Get-SuiteNames $legend.Suites
    $xp = 'server/lobby/test/bugreports05.test.js', 'server/lobby/test/bugreports04.test.js', 'server/lobby/test/country_totals.test.js', 'aln-bugreports04-xp-tests', 'aln-incident-tests --mission-totals'
    $gpu = 'aln-bugreports01-shader-tests', 'aln-bugreports01-trace-tests', 'aln-spawn-loop-bound-tests --bugreports01', 'aln-device-lost-tests', 'aln-wave64-ballot-tests', 'aln-wave64-lowering-tests --wave64-ballot', 'aln-gpu-crash-trace-tests --wave64-ballot', 'aln-particle-effects-common-tests'
    Check ($legend.Name -ceq 'BugReports05' -and $legend.GameBuilds.Count -eq 3 -and ($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $xp + $gpu) { "$platform $target" } }) -join '|')) "BugReports05 has exactly its suites, on both platforms: $($names -join '|')"
    $worker = (Read-Text (Join-Path $root $xp[0])) -replace "`r"
    $rows = [regex]::Matches([regex]::Match($worker, '(?ms)^const MUTANTS = \[\n(.*?)^\];').Groups[1].Value, "(?m)^  \{ id: '").Count
    Check ($rows -gt 0 -and $legend.Suites[0].Mutations -eq $rows) "with every changed copy of the Worker: $($legend.Suites[0].Mutations) of $rows"
    $earlier = @(foreach ($name in 'BugReports01', 'BugReports02', 'BugReports04', 'Wave64Ballot', 'WorkerFinal') { (Get-RegisteredReport $reports $name).Suites })
    $lost = @(foreach ($suite in $legend.Suites) { if ($suite.Target -ne $xp[0] -and -not @($earlier | Where-Object { $_.Platform -eq $suite.Platform -and $_.Target -eq $suite.Target -and "$($_.Arguments)" -ceq "$($suite.Arguments)" -and $_.Mutations -eq $suite.Mutations -and $_.MinChecks -eq $suite.MinChecks }).Count) { "$($suite.Platform) $($suite.Target)" } })
    Check ($lost.Count -eq 0) "and the suites of the earlier lots with all they check: $($lost -join ', ')"
    $alone = Get-RegisteredReport $reports 'aln-92uyzj'
    $names = Get-SuiteNames $alone.Suites
    $targets = $xp + (@($gpu[0..1] | ForEach-Object { "$_ --report ALN-92UYZJ" }) + $gpu[2..7])
    Check ($alone.Name -ceq 'ALN-92UYZJ' -and $alone.GameBuilds.Count -eq 3 -and ($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $targets) { "$platform $target" } }) -join '|')) "ALN-92UYZJ is that lot with its own part of the crash suites: $($names -join '|')"

    # --- the 64-lane masks
    $proofs = Read-Text (Join-Path $root 'tests\wave64_ballot_mutants.cmake')
    $written = [regex]::Matches($proofs, '(?m)^    mutant\(').Count
    $masks = Get-RegisteredReport $reports 'wave64ballot'
    $names = Get-SuiteNames $masks.Suites
    $targets = 'aln-wave64-ballot-tests', 'aln-wave64-lowering-tests --wave64-ballot', 'aln-gpu-crash-trace-tests --wave64-ballot'
    Check ($masks.Name -ceq 'Wave64Ballot' -and $masks.GameBuilds.Count -eq 3 -and ($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $targets) { "$platform $target" } }) -join '|')) "Wave64Ballot has exactly its suites, on both platforms: $($names -join '|')"
    $tables = foreach ($table in 'LoweringProof LoweringProofs', 'MetadataProof MetadataProofs') { [regex]::Match(((Read-Text (Join-Path $root 'tests\wave64_ballot_tests.cpp')) -replace "`r"), "(?ms)^const $table\[\] = \{\n(.*?)^\};").Groups[1].Value }
    $rows = @([regex]::Matches(($tables -join ''), '(?m)^    \{\{(\S+), (\w+),') | ForEach-Object { [pscustomobject]@{ Id = $_.Groups[1].Value; Property = $_.Groups[2].Value } })
    Check (@($rows | Select-Object -ExpandProperty Id -Unique).Count -eq $written -and $masks.Suites[0].Mutations -eq $rows.Count -and @($rows | Group-Object Id, Property | Where-Object { $_.Count -gt 1 }).Count -eq 0) "each of the $written changed copies has a check, and the registry counts every check once: $($masks.Suites[0].Mutations) of $($rows.Count)"
    foreach ($file in 'wave64_lowering_tests.cpp', 'gpu_crash_trace_tests.cpp') { Check ((Read-Text (Join-Path $root "tests\$file")).Contains('"--wave64-ballot"')) "$file takes the selector" }
    $entry = @((Read-Text (Join-Path $root 'tools\test-linux-targets.sh')) -split "\r?\n" | Where-Object { $_ -and -not $_.StartsWith('#') })
    Check ($entry[0] -ceq 'exec 2>&1') 'the Linux runner joins its streams before anything is printed, so a warning of a suite is not overwritten'

    # --- the particle loops broken records kept going
    $loops = Get-RegisteredReport $reports 'particleloophardening'
    $names = Get-SuiteNames $loops.Suites
    $targets = 'aln-particle-loop-hardening-tests', 'aln-bugreports01-shader-tests', 'aln-issue26-shader-tests', 'aln-spawn-loop-bound-tests --bugreports01', 'aln-wave64-ballot-tests', 'aln-wave64-lowering-tests --wave64-ballot', 'aln-gpu-crash-trace-tests --wave64-ballot'
    Check ($loops.Name -ceq 'ParticleLoopHardening' -and $loops.GameBuilds.Count -eq 3 -and ($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $targets) { "$platform $target" } }) -join '|')) "ParticleLoopHardening has exactly its suites, on both platforms: $($names -join '|')"
    $written = @([regex]::Matches((Read-Text (Join-Path $root 'tests\particle_loop_hardening_mutants.cmake')), '(?m)^mutant\(([a-z0-9-]+)') | ForEach-Object { $_.Groups[1].Value })
    $source = (Read-Text (Join-Path $root 'tests\particle_loop_hardening_tests.cpp')) -replace "`r"
    $rows = @([regex]::Matches([regex]::Match($source, '(?ms)^constexpr Proof Proofs\[\] = \{\n(.*?)^\};').Groups[1].Value, '(?m)^    \{\{(Revision6|"[a-z-]+"), ') | ForEach-Object { $_.Groups[1].Value.Trim('"') -replace '^Revision6$', 'as-revision-6-left-it' })
    Check ($written.Count -gt 0 -and (@($rows | Sort-Object -Unique) -join '|') -eq (@($written | Sort-Object) -join '|') -and $loops.Suites[0].Mutations -eq $rows.Count) "each of the $($written.Count) changed copies has a check, and the registry counts them all: $($loops.Suites[0].Mutations) of $($rows.Count)"
    $wrong = @(foreach ($suite in $loops.Suites[1], $loops.Suites[2], $loops.Suites[4]) { $from = @($lot.Suites; $masks.Suites; (Get-RegisteredIssue $registry 26).Suites) | Where-Object { $_.Target -eq $suite.Target } | Select-Object -First 1; if ($from.Mutations -ne $suite.Mutations) { $suite.Target } })
    Check ($wrong.Count -eq 0) "with every counter-proof of the earlier lots: $($wrong -join ', ')"

    # --- the sixth lot: slow menus and slow motion below 60 FPS
    $speed6 = Get-RegisteredReport $reports 'bugreports06'
    $slow = Get-RegisteredReport $reports 'aln-m6m8eg'
    $own = 'aln-bugreports06-stepper-tests', 'aln-bugreports06-menu-tests', 'aln-bugreports06-simulation-tests', 'aln-bugreports06-original-tests', 'aln-bugreports06-video-tests'
    $near = 'aln-stepper-diag-tests', 'aln-resolution-patch-tests', 'aln-gameplay-frame-rate-tests', 'aln-frame-pacing-tests', 'aln-build-diagnostics-tests', 'aln-effect-counts-tests', 'aln-issue25-particle-lifetime-tests --bugreports06', 'aln-mouse-input-tests --bugreports06', 'aln-online-hle-tests --bugreports06', 'aln-cheat-integrity-proof-tests --bugreports06', 'aln-bugreports02-phasing-tests', 'aln-incident-tests --performance-report'
    foreach ($entry in @(, @($speed6, 'BugReports06', '')) + @(, @($slow, 'ALN-M6M8EG', ' --report ALN-M6M8EG'))) {
        $names = Get-SuiteNames $entry[0].Suites
        $targets = @($own | ForEach-Object { "$_$($entry[2])" }) + $near
        Check ($entry[0].Name -ceq $entry[1] -and $entry[0].GameBuilds.Count -eq 3 -and ($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $targets) { "$platform $target" } }) -join '|')) "$($entry[1]) has exactly its suites, on both platforms: $($names -join '|')"
        foreach ($suite in $entry[0].Suites | Where-Object { $own -contains $_.Target }) {
            $written = [regex]::Matches((Read-Text (Join-Path $root "tests\$(($suite.Target -replace '^aln-') -replace '-', '_').cpp")), '\{"[a-z0-9-]+", "", "').Count
            Check ($written -gt 0 -and $suite.Mutations -eq $written) "$($suite.Target) counts its counter-proofs: $($suite.Mutations) of $written"
        }
    }

    # --- the seventh lot: the league XP past 31 bits
    $own = 'server/lobby/test/bugreports07.test.js', 'aln-bugreports07-league-xp-tests'
    $page = 'aln-bugreports07-launcher-tests'
    $targets = $own + @($page, 'aln-rankings-tests', 'aln-unx-tests', 'aln-unx-assignments-tests', 'server/lobby/test/rankings.test.js')
    foreach ($name in 'BugReports07', 'ALN-B2J5JN') {
        $whole = Get-RegisteredReport $reports $name.ToLowerInvariant()
        $names = Get-SuiteNames $whole.Suites
        Check ($whole.Name -ceq $name -and $whole.GameBuilds.Count -eq 3 -and ($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $targets) { "$platform $target" } }) -join '|')) "$name has exactly its suites, on both platforms: $($names -join '|')"
        Check ((@($whole.Suites | Where-Object { $_.Lobby } | ForEach-Object { $_.Target } | Select-Object -Unique) -join '|') -ceq $own[1]) 'the one that signs in gets a lobby of its own'
        $worker = (Read-Text (Join-Path $root $own[0])) -replace "`r"
        $rows = [regex]::Matches([regex]::Match($worker, '(?ms)^const MUTANTS = \[\n(.*?)^\];').Groups[1].Value, "(?m)^  \{ id: '").Count
        Check ($rows -gt 0 -and $whole.Suites[0].Mutations -eq $rows) "with every changed copy of the Worker: $($whole.Suites[0].Mutations) of $rows"
        $rows = [regex]::Matches((Read-Text (Join-Path $root 'tests\bugreports07_league_xp_tests.cpp')), '\{"[a-z0-9-]+", "", "').Count
        Check ($rows -gt 0 -and $whole.Suites[1].Mutations -eq $rows) "and of the client: $($whole.Suites[1].Mutations) of $rows"
        $rows = [regex]::Matches((Read-Text (Join-Path $root 'tests\bugreports07_launcher_tests.cpp')), '\{"launcher-[a-z-]+", "').Count
        Check ($rows -gt 0 -and $whole.Suites[2].Target -ceq $page -and $whole.Suites[2].Mutations -eq $rows) "and of the launcher's page: $($whole.Suites[2].Mutations) of $rows"
    }

    # --- what the older builds lack of 1.06
    $league = 'server/lobby/test/league_build_parity.test.js', 'aln-league-parity-tests', 'aln-bugreports07-league-xp-tests'
    $also = 'aln-unx-assignments-tests', 'aln-bugreports04-xp-tests', 'aln-bugreports02-phasing-tests', 'aln-bugreports06-original-tests', 'aln-rankings-tests', 'aln-text-fix-tests', 'aln-save-builds-tests', 'aln-savedata-tests', 'aln-integrity-released-tests', 'aln-online-view-tests', 'aln-options-shortcut-tests'
    $signingIn = @{ GameBuildParity = $league[1..2] + $also[1]; LeagueBuildParity = $league[1..2] }
    $parity = @{ GameBuildParity = @('aln-build-parity-tests', 'aln-build-parity-behaviour-tests', 'aln-six-difficulties-tests', 'aln-level-cap-tests', 'aln-departed-player-tests', 'server/lobby/test/level_cap.test.js') + $league + $also; LeagueBuildParity = $league }
    # The name of a changed copy: letters and digits, with single dots, hyphens and underscores between them.
    $id = '[A-Za-z0-9]+(?:[._-][A-Za-z0-9]+)*'
    $rows = @{
        'aln-build-parity-tests' = 'tests\build_parity_tests.cpp', "(?m)^    \{`"($id)`", `"[^\n{]*, (?:\d{1,2}|[A-Z]\w*)\},"
        'aln-build-parity-behaviour-tests' = 'tests\build_parity_behaviour_tests.cpp', "(?m)^    \{`"($id)`", `"[^\n{]*, \d{1,2}\},"
        'aln-six-difficulties-tests' = 'tests\six_difficulties_tests.cpp', "(?m)^    \{`"($id)`", `"[^\n]*, \d{1,2}\},"
        'aln-level-cap-tests' = 'tests\level_cap_tests.cpp', "(?m)^    \{`"($id)`", `"[^\n]*, \d{1,2}\},"
        'aln-departed-player-tests' = 'tests\departed_player_tests.cpp', "(?m)^    \{`"($id)`", `"[^\n]*, \d{1,2}\},"
        'server/lobby/test/level_cap.test.js' = 'server\lobby\test\level_cap.test.js', "(?m)^  \{ id: '($id)'"
        'aln-save-builds-tests' = 'tests\save_builds_tests.cpp', "(?m)^    \{`"($id)`", [A-Za-z]+, `"[^\n]*`"\},"
        'aln-league-parity-tests' = 'tests\league_parity_tests.cpp', "(?m)^    \{`"($id)`", `"[^\n]*, \d{1,2}\},"
        'server/lobby/test/league_build_parity.test.js' = 'server\lobby\test\league_build_parity.test.js', "(?m)^  \{ id: '($id)'"
    }
    foreach ($case in @(@('a.dot', 1), @('a-hyphen', 1), @('an_underscore', 1), @('300-vertices', 1), @('1.06', 1), @('A-b_c.D-9', 1), @('', 0), @('a space', 0), @('-first', 0), @('last.', 0), @('two--hyphens', 0), @('a:colon', 0), @('a*', 0))) {
        Check ([regex]::Matches("    {`"$($case[0])`", `"what is seen`", 12},`n", $rows['aln-build-parity-tests'][1]).Count -eq $case[1]) "'$($case[0])' counts $($case[1]) times as the name of a changed copy"
    }
    foreach ($line in '    {"no-property", "what is seen"},', '    {"no-symptom", 12},', '    {"open", "what is seen", 12', '    // {"left-out", "what is seen", 12},') { Check (-not [regex]::IsMatch("$line`n", $rows['aln-build-parity-tests'][1])) "an incomplete row counts for nothing: $line" }
    $written = @{}
    foreach ($target in $rows.Keys) {
        $file, $pattern = $rows[$target]
        $ids = @([regex]::Matches((Read-Text (Join-Path $root $file)), $pattern) | ForEach-Object { $_.Groups[1].Value })
        $written[$target] = $ids.Count
        $twice = @($ids | Group-Object | Where-Object { $_.Count -gt 1 } | ForEach-Object { $_.Name })
        Check ($ids.Count -gt 0 -and $twice.Count -eq 0) "$file names every changed copy once: $($twice -join ', ')"
    }
    # one changed copy of the league suite is written where it runs, not in its table
    $written['aln-league-parity-tests'] += [regex]::Matches((Read-Text (Join-Path $root 'tests\league_parity_tests.cpp')), "CheckMutant\(\{`"$id`"").Count
    foreach ($name in $parity.Keys) {
        $whole = Get-RegisteredReport $reports $name.ToLowerInvariant()
        $names = Get-SuiteNames $whole.Suites
        Check ($whole.Name -ceq $name -and $whole.GameBuilds.Count -eq 3 -and ($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $parity[$name]) { "$platform $target" } }) -join '|')) "$name has exactly its suites, on both platforms: $($names -join '|')"
        Check ((@($whole.Suites | Where-Object { $_.Lobby } | ForEach-Object { $_.Target } | Select-Object -Unique) -join '|') -ceq ($signingIn[$name] -join '|')) 'those that sign in get a lobby of their own'
        foreach ($suite in $whole.Suites | Where-Object { $written.ContainsKey($_.Target) }) { Check ($suite.Mutations -gt 0 -and $suite.Mutations -eq $written[$suite.Target]) "$($suite.Target) counts every changed copy: $($suite.Mutations) of $($written[$suite.Target])" }
    }

    # --- the review of everything since version 0.3.0
    $review = Get-RegisteredReport $reports 'post030review'
    $scripts = @($review.Suites | Where-Object { (Get-RegisteredKind $_) -eq 'script' } | ForEach-Object { $_.Target }) -join '|'
    Check ($review.Name -ceq 'Post030Review' -and $review.GameBuilds.Count -eq 3 -and $scripts -ceq 'tests/validation_tests.ps1|tests/issue_selection_tests.ps1|tests/gate_tests.ps1|tests/release_inputs_tests.ps1|tests/ubuntubuild_tests.ps1') "Post030Review runs the tests of the runner too: $scripts"
    $counted = @{
        'aln-save-builds-tests' = $written['aln-save-builds-tests']
        'aln-shared-profile-tests' = [regex]::Matches((Read-Text (Join-Path $root 'tests\shared_profile_tests.cpp')), $rows['aln-save-builds-tests'][1]).Count
        'aln-build-parity-tests' = $written['aln-build-parity-tests']
        'server/lobby/test/worker_final.test.js' = [regex]::Matches([regex]::Match(((Read-Text (Join-Path $root 'server\lobby\test\worker_final.test.js')) -replace "`r"), '(?ms)^const MUTANTS = \[\n(.*?)^\];').Groups[1].Value, "(?m)^  \{ id: '").Count
    }
    foreach ($target in $counted.Keys) {
        $found = @($review.Suites | Where-Object { $_.Target -eq $target })
        Check ($found.Count -eq 2 -and $counted[$target] -gt 0 -and @($found | Where-Object { $_.Mutations -ne $counted[$target] }).Count -eq 0) "$target counts every changed copy on both platforms: $($found[0].Mutations) of $($counted[$target])"
    }

    # --- what changed since version 0.3.0, in every build on both platforms
    $release = Get-RegisteredReport $reports 'release040parity'
    $three = 'CUSA00062-1.06', 'CUSA00062-1.00', 'CUSA04430-1.00'
    $programs = @($release.Suites | Where-Object { -not (Test-ScriptTarget $_.Target) })
    $onWindows, $onLinux = foreach ($platform in 'Windows', 'Linux') { (@($programs | Where-Object { $_.Platform -eq $platform } | ForEach-Object { "$($_.Target) $($_.Arguments -join ' ') $($_.Mutations) $($_.MinChecks) $($_.Builds -join ',')" }) -join '|') }
    Check ($release.Name -ceq 'Release040Parity' -and ($release.GameBuilds -join ',') -ceq ($three -join ',') -and $onWindows -and $onWindows -ceq $onLinux) "Release040Parity asks the same of Windows and Linux: $onWindows"
    $unnamed = @($programs | Where-Object { ($_.Builds -join ',') -cne ($three -join ',') } | ForEach-Object { $_.Target } | Select-Object -Unique) -join '|'
    Check ($unnamed -ceq 'aln-text-languages-tests|aln-pr30-particle-memory-tests|aln-save-builds-tests|aln-shared-profile-tests|aln-load-exec-tests|aln-update-network-tests|aln-launcher-startup-tests|aln-paths-tests|aln-update-tests|aln-pipeline-cache-tests|aln-gpu-fault-artifact-tests|aln-incident-tests|aln-addon-install-tests|aln-mouse-aim-tests|aln-mouse-launcher-tests|aln-recomplauncher-tests|aln-shader-translate-tests') "every suite that reads the game names the three builds; those on made-up data are: $unnamed"
    $readers = @{ 'script_blocks.h' = 1; 'effect_counts_image.h' = 1; 'real_shader_harness.h' = 1; 'game_buttons.h' = 1; 'script_hook_tests.cpp' = 1; 'aim_camera_tests.cpp' = 1; 'true_ultrawide_tests.cpp' = 1 }
    $silent = @($readers.Keys | Where-Object { [regex]::Matches((Read-Text (Join-Path $root "tests\$_")), '\bGameBuild(?:File)?Read\(').Count -lt $readers[$_] })
    Check ($silent.Count -eq 0) "each reader of the prepared builds names the build: $($silent -join ', ')"
    foreach ($target in $counted.Keys | Where-Object { $_ -like 'aln-*' }) {
        $found = @($release.Suites | Where-Object { $_.Target -eq $target })
        Check ($found.Count -eq 2 -and @($found | Where-Object { $_.Mutations -ne $counted[$target] }).Count -eq 0) "and $target counts every changed copy there too"
    }
    # --- the final review: what it changed on both platforms, and what Linux had not run
    $final = Get-RegisteredReport $reports 'release040finalreview'
    foreach ($target in 'aln-save-builds-tests', 'aln-shared-profile-tests') {
        $found = @($final.Suites | Where-Object { $_.Target -eq $target })
        Check (((@($found | ForEach-Object { $_.Platform }) -join ',') -ceq 'Windows,Linux') -and @($found | Where-Object { $_.Mutations -ne $counted[$target] }).Count -eq 0) "Release040FinalReview runs $target on both platforms with every changed copy"
    }
    $late = @($final.Suites | Where-Object { $_.Platform -eq 'Linux' -and $_.Target -in 'aln-true-ultrawide-tests', 'aln-update-network-tests', 'aln-launcher-startup-tests', 'aln-addon-install-tests' })
    Check ($late.Count -eq 4) "the four suites without a pass on Linux are in it: $(($late | ForEach-Object { $_.Target }) -join ', ')"

    # --- what the full Linux run left open: every Python suite of tools/build.sh, and no file that is not there
    $fix = Get-RegisteredReport $reports 'release040linuxfix'
    $python = @($fix.Suites | Where-Object { (Get-RegisteredKind $_) -ceq 'linux-python' } | ForEach-Object { $_.Target } | Sort-Object)
    $inBuild = [regex]::Match((Read-Text (Join-Path $root 'tools\build.sh')), '(?m)^python_tests=\(([^)]*)\)').Groups[1].Value.Trim() -split '\s+'
    $inBuild = @(@($inBuild) + 'tools/prompts/verify_prompts.py', 'scripts/feature_parity.py' | Sort-Object)
    Check ($python.Count -eq 20 -and ($python -join '|') -ceq ($inBuild -join '|')) "Release040LinuxFix runs every Python suite of tools/build.sh: $($python -join ', ')"
    $absent = @($fix.Suites | Where-Object { $_.Target -notlike 'aln-*' -and -not (Test-Path -LiteralPath (Join-Path $root $_.Target)) })
    Check ($absent.Count -eq 0) "and names only files that exist: $(($absent | ForEach-Object { $_.Target }) -join ', ')"
    $kinds = @($fix.Suites | Where-Object { $_.Target -like '*.sh' -or $_.Target -like '*.mjs' } | ForEach-Object { "$($_.Platform) $(Get-RegisteredKind $_)" })
    Check (($kinds -join '|') -ceq 'Linux linux-shell|Linux linux-workerd') "the shell and workerd files run in Linux only: $($kinds -join ', ')"
    $ends = [regex]::Matches((Read-Text (Join-Path $root 'tests\load_exec_tests.cpp')), $rows['aln-level-cap-tests'][1]).Count
    $found = @($release.Suites | Where-Object { $_.Target -eq 'aln-load-exec-tests' })
    Check ($found.Count -eq 2 -and $ends -gt 0 -and @($found | Where-Object { $_.Mutations -ne $ends }).Count -eq 0) "aln-load-exec-tests counts every changed copy on both platforms: $ends"
    # A build dropped from the lot while a suite still needs it is a broken registry, not a shorter run.
    foreach ($dropped in $three) {
        $record = [pscustomobject]@{ gameBuilds = @($three | Where-Object { $_ -ne $dropped }); suites = @([pscustomobject]@{ target = 'aln-aim-camera-tests'; description = 'x'; builds = $three }) }
        $refusal = try { $null = Get-RegisteredSuites $record 'here'; '' } catch { "$_" }
        Check ($refusal -clike "here: aln-aim-camera-tests reads '$dropped'*") "a lot without $dropped is refused: $refusal"
    }
    $record = [pscustomobject]@{ gameBuilds = $three; suites = @([pscustomobject]@{ target = 'aln-aim-camera-tests'; description = 'x'; builds = $three }) }
    Check (@(Get-RegisteredSuites $record 'here' | Where-Object { $_.Builds.Count -eq 3 }).Count -eq 2) 'and a whole one asks for the three on both platforms'
    Check ($gate.Contains('Builds = $row.Builds') -and $gate.Contains('Get-ValidationUnreadBuilds $lines $suite.Options[''Builds'']')) 'the test run fails a suite that never read one of its builds'
    $quiet = [regex]::Matches($linux, "grep -q?E '\^\\s\*skipped").Count
    Check ([regex]::Matches($linux, "grep -q?iE '\^\\s\*skipped").Count -eq 2 -and $quiet -eq 0) 'the Linux run lists SKIPPED parts whatever their case'

    # --- the effects' counters on pages of their own (PR #30)
    $memory = Get-RegisteredReport $reports 'pr30particlememory'
    $names = Get-SuiteNames $memory.Suites
    $targets = 'aln-effect-counts-tests', 'aln-pr30-particle-memory-tests', 'aln-issue13-memory-coherence-tests', 'aln-issue13-readback-tests', 'aln-particle-effects-common-tests', 'aln-gpu-write-through-tests', 'aln-aim-camera-tests'
    Check ($memory.Name -ceq 'PR30ParticleMemory' -and $memory.GameBuilds.Count -eq 3 -and ($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $targets) { "$platform $target" } }) -join '|')) "PR30ParticleMemory has exactly its suites, on both platforms: $($names -join '|')"
    $written = @{
        'aln-effect-counts-tests' = [regex]::Matches((Read-Text (Join-Path $root 'tests\effect_counts_mutants.cmake')), '(?m)^mutant\(').Count
        'aln-pr30-particle-memory-tests' = [regex]::Matches(((Read-Text (Join-Path $root 'tests\issue13_mutants.cmake')) -split 'KIND STREQUAL "new-buffers"\)')[1], '(?m)^    mutant\(').Count
    }
    foreach ($suite in $memory.Suites[0..1]) { Check ($suite.Mutations -gt 0 -and $suite.Mutations -eq $written[$suite.Target]) "$($suite.Target) counts every changed copy: $($suite.Mutations) of $($written[$suite.Target])" }
    $wrong = @(foreach ($suite in $memory.Suites[2..4]) { $from = @((Get-RegisteredIssue $registry 13).Suites; (Get-RegisteredIssue $registry 11).Suites) | Where-Object { $_.Target -eq $suite.Target } | Select-Object -First 1; if ($from.Mutations -ne $suite.Mutations) { $suite.Target } })
    Check ($wrong.Count -eq 0) "with every counter-proof of the issues' suites: $($wrong -join ', ')"

    # --- the characters version 0.3.0 marked as modified
    $marks = Get-RegisteredReport $reports 'characterintegrityrecovery'
    $names = Get-SuiteNames $marks.Suites
    $targets = 'aln-integrity-released-tests', 'aln-integrity-recovery-tests', 'aln-cheat-integrity-tests', 'aln-cheat-integrity-proof-tests', 'aln-script-hook-tests', 'aln-unx-tests',
        'server/lobby/test/integrity.test.js', 'server/lobby/test/integrity_recovery.test.js', 'server/lobby/test/country_totals.test.js', 'server/lobby/test/worker_rollback.test.js'
    Check ($marks.Name -ceq 'CharacterIntegrityRecovery' -and $marks.GameBuilds.Count -eq 3 -and ($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $targets) { "$platform $target" } }) -join '|')) "CharacterIntegrityRecovery has exactly its suites, on both platforms: $($names -join '|')"
    $written = @{
        'aln-integrity-recovery-tests' = @([regex]::Matches((Read-Text (Join-Path $root 'tests\integrity_recovery_mutants.cmake')), '(?m)^switched\(([\w-]+)') | ForEach-Object { $_.Groups[1].Value } | Select-Object -Unique).Count
        'server/lobby/test/integrity_recovery.test.js' = [regex]::Matches((Read-Text (Join-Path $root 'server\lobby\test\integrity_recovery.test.js')), "(?m)^  \{ id: '").Count
    }
    $amnesty = Get-RegisteredReport $reports 'characterintegrityamnesty'
    $names = Get-SuiteNames $amnesty.Suites
    $targets = @('server/lobby/test/integrity_amnesty.test.js', 'server/lobby/test/integrity_amnesty_cost.test.js', 'server/lobby/test/integrity_amnesty_scale.test.js', 'aln-integrity-amnesty-tests', 'aln-integrity-amnesty-worker-tests', 'aln-integrity-released-tests', 'aln-integrity-recovery-tests', 'aln-cheat-integrity-tests', 'aln-unx-tests') +
        @('integrity', 'integrity_recovery', 'country_totals', 'worker_rollback', 'compatibility', 'invasion', 'invasion_admission', 'invasion_cancel', 'invasion_encounters', 'abuse', 'metrics' | ForEach-Object { "server/lobby/test/$_.test.js" })
    Check ($amnesty.Name -ceq 'CharacterIntegrityAmnesty' -and $amnesty.GameBuilds.Count -eq 3 -and ($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { foreach ($target in $targets) { "$platform $target" } }) -join '|')) "CharacterIntegrityAmnesty has exactly its suites, on both platforms: $($names -join '|')"
    Check ((@($amnesty.Suites | Where-Object { $_.Lobby } | ForEach-Object { $_.Target } | Select-Object -Unique) -join '|') -ceq 'aln-integrity-amnesty-worker-tests') 'the one that signs in gets a lobby of its own'
    $written['aln-integrity-amnesty-tests'] = @([regex]::Matches((Read-Text (Join-Path $root 'tests\integrity_amnesty_mutants.cmake')), '(?m)^switched\(([\w-]+)') | ForEach-Object { $_.Groups[1].Value } | Select-Object -Unique).Count
    $written['server/lobby/test/integrity_amnesty.test.js'] = [regex]::Matches((Read-Text (Join-Path $root 'server\lobby\test\integrity_amnesty.test.js')), "(?m)^  \{ id: '").Count
    foreach ($part in 'cost', 'scale') { $written["server/lobby/test/integrity_amnesty_$part.test.js"] = [regex]::Matches((Read-Text (Join-Path $root "server\lobby\test\integrity_amnesty_$part.test.js")), "(?m)^  \{ id: '").Count }
    foreach ($suite in $marks.Suites[1], $marks.Suites[7], $amnesty.Suites[0], $amnesty.Suites[1], $amnesty.Suites[2], $amnesty.Suites[3]) { Check ($suite.Mutations -gt 0 -and $suite.Mutations -eq $written[$suite.Target]) "$($suite.Target) counts every changed copy: $($suite.Mutations) of $($written[$suite.Target])" }

    $issue = Get-RegisteredIssue $registry 8
    $names = Get-SuiteNames $issue.Suites
    Check (($names -join '|') -eq (@(foreach ($platform in 'Windows', 'Linux') { "$platform aln-bugreports01-shader-tests --first-mission"; "$platform aln-bugreports01-trace-tests" }) -join '|') -and $issue.Title -like '*nothing here confirms its cause*') "issue 8 has the part of a first mission and claims no cause: $($issue.Title) $($names -join '|')"
    Check ($issue.Suites[0].Mutations -eq $lot.Suites[0].Mutations - $hashes -and $issue.Suites[1].Mutations -eq $lot.Suites[1].Mutations) 'with the same counter-proofs, but for the hashes of each build'
    foreach ($name in 'BugReports', 'BugReports011', 'ALN-G88X4', '*', 'issue #26') { Check ($null -eq (Get-RegisteredReport $reports $name)) "'$name' is no report, but text for the whole table" }

    # --- the numbers as they are typed
    foreach ($case in @(@(@('25,11,23'), '11 23 25'), @(@('25', '11', '23'), '11 23 25'), @(@('25,25, 11'), '11 25'), @(@('26'), '26'))) { Check ((Get-NumbersProblem $case[0]) -eq "read as $($case[1])") "-Issue $($case[0] -join ' ') is $($case[1]): $(Get-NumbersProblem $case[0])" }
    foreach ($value in '', ',', '25,', '25,,11', '0', '25,0', '-25', '25 11', '25;11', 'GPU', '2.5', '1234567') { Check ((Get-NumbersProblem $value) -like '-Issue takes issue numbers*nothing was run') "-Issue '$value' is refused: $(Get-NumbersProblem $value)" }

    # --- what counts as a counter-proof that was noticed
    $outcomes = 'DETECTED', 'SURVIVED', 'BASELINE FAILED', 'NOT EXERCISED', 'INFRASTRUCTURE ERROR'
    $parsed = @(Get-ValidationMutations @($outcomes | ForEach-Object { "MUTATION $_ $($_.ToLowerInvariant() -replace ' ', '-') | property: kept | expected: a ""b"" | observed: x where ""a | b"" belongs" }))
    Check ((@($parsed | ForEach-Object { $_.Outcome }) -join '|') -ceq ($outcomes -join '|')) 'every outcome of a counter-proof is read'
    Check (@($parsed | Where-Object { $_.Detected }).Count -eq 1 -and $parsed[0].Detected) 'and only DETECTED counts as noticed'
    Check ($parsed[2].Id -ceq 'baseline-failed' -and $parsed[2].Property -ceq 'kept' -and $parsed[2].Expected -ceq 'a "b"' -and $parsed[2].Observed -ceq 'x where "a | b" belongs') 'with its property, the symptom expected and what was seen'
    $twice = @(Get-ValidationMutations 'MUTATION SURVIVED one | property: p | expected: e | observed: o', 'MUTATION DETECTED one | property: p | expected: e | observed: o')
    Check ($twice.Count -eq 1 -and -not $twice[0].Detected) 'a counter-proof reported twice is noticed only if it was both times'
    $shared = @(Get-ValidationMutations 'MUTATION BASELINE FAILED one | property: p | expected: e | observed: o', 'MUTATION DETECTED one | property: q | expected: e | observed: o')
    Check ($shared.Count -eq 2 -and @($shared | Where-Object { $_.Detected }).Count -eq 1 -and (Get-MutantCount @([pscustomobject]@{ Mutations = $shared })) -eq 1) 'one mistake checked against two properties is two counter-proofs of one mutant, and neither hides the other'
    $whole = 'MUTATION DETECTED one | property: p | expected: e | observed: o'
    $message = 'GPU [Render.Recompiler] <Warning> lower.cpp:1 Report: text'
    $torn = 'MUTATION DETECTED two | proper' + $message
    $inside = "MUTATION DETECTED two | property: p | expected: e | observed: o$message"
    Check ((@(Get-ValidationTornMutations $whole, $message, $torn, 'ty: p | expected: e | observed: o', $inside) -join '#') -ceq "$torn#$inside") 'a record torn by a message is told from a whole one and from the message'
    Check (@(Get-ValidationMutations 'MUTATION UNKNOWN one | property: p | expected: e | observed: o', 'MUTATION DETECTED one').Count -eq 0) 'and any other line is none'

    $record = { param($Outcome, $Id) "MUTATION $Outcome $Id | property: p | expected: e | observed: o" }
    $counted = Get-MutationCounts @(
        [pscustomobject]@{ Expected = 5; Mutations = @(Get-ValidationMutations (& $record 'DETECTED' 'a'), (& $record 'SURVIVED' 'b'), (& $record 'BASELINE FAILED' 'c'), (& $record 'NOT EXERCISED' 'd'), (& $record 'INFRASTRUCTURE ERROR' 'e')) }
        [pscustomobject]@{ Expected = 7; Mutations = @() }
        [pscustomobject]@{ Expected = 1; Mutations = @(Get-ValidationMutations (& $record 'DETECTED' 'a'), (& $record 'DETECTED' 'f')) })
    $said = "$($counted.Expected) $($counted.Executed) $($counted.Detected) $($counted.Survived) $($counted.BaselineFailed) $($counted.NotExecuted) $($counted.Infrastructure)"
    Check ($said -ceq '14 5 3 1 1 8 1') "a suite that never ran leaves its counter-proofs not executed, and only a run mistake is an execution: $said"
    Check ($counted.Expected -eq $counted.Executed + $counted.NotExecuted + $counted.Infrastructure) 'each counter-proof is counted in one place'

    # --- registries that must be refused
    $suite = '{ "target": "aln-a-tests" }'
    Check ((Get-RegistryProblem "{ `"issues`": [ { `"number`": 26, `"suites`": [ $suite ] } ] }" 25) -like 'no test is registered for issue #25 (registered: #26)*nothing was run') 'an unknown issue is named with the known ones'
    Check ((Get-RegistryProblem '{ "issues": [] }') -like '*(registered: none)*') 'an empty registry knows no issue'
    Check ((Get-RegistryProblem '{ "issues": [ { "number": 26, "suites": [] } ] }') -like 'issue #26 has no suite*nothing was run') 'an issue without suites is an error'
    Check ((Get-RegistryProblem "{ `"issues`": [ { `"number`": 26, `"suites`": [ $suite ] }, { `"number`": 26, `"suites`": [ $suite ] } ] }") -like '*twice') 'an issue registered twice is refused'
    Check ((Get-RegistryProblem "{ `"issues`": [ { `"number`": `"26 GPU`", `"suites`": [ $suite ] } ] }") -like '*is not an issue number') 'only numbers are issues'
    Check ((Get-RegistryProblem '{ "issues": [ { "number": 26, "suites": [ { "target": "alienation" } ] } ] }') -like '*is not a test target') 'only test targets are suites'
    Check ((Get-RegistryProblem '{ "issues": [ { "number": 26, "suites": [ { "target": "aln-a-tests", "platforms": ["Mac"] } ] } ] }') -like "*runs on 'Mac'") 'only Windows and Linux are platforms'
    Check ((Get-RegistryProblem '{ "issues": [ { "number": 26, "suites": [ { "target": "tests/a_tests.ps1", "platforms": ["Windows", "Linux"] } ] } ] }') -like '*runs on Windows only') 'a test script has no Linux'
    foreach ($odd in 'tests/../a_tests.ps1', 'tests/a.ps1', 'tools/a_tests.ps1', 'tests\\a_tests.ps1') { Check ((Get-RegistryProblem "{ `"issues`": [ { `"number`": 26, `"suites`": [ { `"target`": `"$odd`" } ] } ] }") -like '*is not a test target') "'$odd' is no test script" }
    Check ((Get-RegistryProblem '{ not json') -like '*cannot be read*') 'a damaged registry is refused'
    $file = Join-Path $work 'registry.json'
    Write-Text $file '{ "issues": [ { "number": 4, "suites": [ { "target": "tests/a_tests.ps1" }, { "target": "aln-a-tests" } ] } ] }'
    $names = @((Get-RegisteredIssue $file 4).Suites | ForEach-Object { "$($_.Platform) $($_.Target) $(Get-RegisteredKind $_)" }) -join '|'
    Check ($names -eq 'Windows tests/a_tests.ps1 script|Windows aln-a-tests exe|Linux aln-a-tests linux') "a test script is a suite of Windows: $names"
    Write-Text $file '{ "issues": [ { "number": 3, "suites": [ { "target": "aln-a-tests" }, { "target": "aln-a-tests" }, { "target": "aln-a-tests", "arguments": ["--b"] }, { "target": "aln-c-tests", "platforms": ["Linux"] } ] } ] }'
    $names = @((Get-RegisteredIssue $file 3).Suites | ForEach-Object { "$($_.Platform) $($_.Target) $($_.Arguments -join ' ')".Trim() }) -join '|'
    Check ($names -eq 'Windows aln-a-tests|Windows aln-a-tests --b|Linux aln-a-tests|Linux aln-a-tests --b|Linux aln-c-tests') "a suite named twice runs once, other arguments are another suite, a platform can be left out: $names"

    $file = Join-Path $work 'bugreports.json'
    Check ((Get-ReportProblem "{ `"reports`": [ { `"name`": `"ALN-AAAAAA`", `"suites`": [ $suite ] }, { `"name`": `"aln-aaaaaa`", `"suites`": [ $suite ] } ] }") -like '*bugreports.json registers aln-aaaaaa twice') 'a report registered twice is refused'
    Check ((Get-ReportProblem '{ "reports": [ { "name": "ALN-AAAAAA", "suites": [] } ] }') -like 'ALN-AAAAAA has no suite*nothing was run') 'a report without suites is an error'
    Check ((Get-ReportProblem "{ `"reports`": [ { `"name`": `"ALN *`", `"suites`": [ $suite ] } ] }") -like '*is not a name') 'a name is no pattern'
    Check ((Get-ReportProblem '{ "reports": [ { "name": "ALN-AAAAAA", "suites": [ { "target": "alienation" } ] } ] }') -like 'tools\bugreports.json, ALN-AAAAAA*is not a test target') 'only test targets are suites of a report'
    Check ((Get-ReportProblem '{ not json') -like 'tools\bugreports.json cannot be read*') 'a damaged report registry is refused'

    Write-Host ('{0,6:N1} s | registries' -f $clock.Elapsed.TotalSeconds)

    # --- tools\test.ps1 on a copied tree
    $tree = Join-Path $work ('tree a' + [char]0x00e7 + [char]0x65e5)
    $temp = Join-Path $work 'temp'
        $bin = Join-Path $work 'bin'
    $built = Join-Path $tree 'build\cmake\clang64\bin'
    New-Item -ItemType Directory -Path (Join-Path $tree 'tools'), (Join-Path $tree 'tests\support'), (Join-Path $tree 'gpu'), $built, $temp, $bin | Out-Null
    Copy-Item -Path (Join-Path $root 'tools\*.ps1'), (Join-Path $root 'tools\tree_snapshot.py') -Destination (Join-Path $tree 'tools')
    Copy-Item -LiteralPath (Join-Path $root 'tests\support\test_temp_dir.ps1') -Destination (Join-Path $tree 'tests\support')
    Write-Text (Join-Path $tree 'CMakeLists.txt') "project(alienation_pc VERSION 9.9.9 LANGUAGES C)`n"
    Write-Text (Join-Path $tree '.gitignore') "/build/`n"
    Write-Text (Join-Path $tree 'gpu\deps.txt') "# none`n"
    Write-Text (Join-Path $tree 'build\cmake\clang64\build.ninja') "# stand-in`n"
    Write-Text (Join-Path $tree 'tools\issues.json') @'
{ "issues": [
  { "number": 26, "title": "Stand-in", "suites": [ { "target": "aln-a-tests", "description": "first", "mutations": 2 }, { "target": "aln-b-tests", "arguments": ["--part"], "description": "second" } ] },
  { "number": 27, "title": "Another", "suites": [ { "target": "aln-b-tests", "description": "second" } ] },
  { "number": 28, "title": "Needs a game", "gameBuilds": ["CUSA00062-1.06"], "suites": [ { "target": "aln-b-tests", "description": "second" } ] },
  { "number": 29, "title": "Shares", "suites": [ { "target": "aln-a-tests", "description": "first", "mutations": 2 }, { "target": "aln-b-tests", "description": "second" } ] }
] }
'@
    Write-Text (Join-Path $tree 'tools\bugreports.json') @'
{ "reports": [
  { "name": "Crashes01", "title": "Stand-in reports", "suites": [ { "target": "aln-a-tests", "description": "first", "mutations": 2 }, { "target": "aln-b-tests", "arguments": ["--part"], "description": "second" } ] },
  { "name": "League01", "title": "Needs Node.js", "suites": [ { "target": "aln-a-tests", "description": "first", "mutations": 2 },
    { "target": "server/lobby/test/sample.test.js", "platforms": ["Linux"], "description": "Worker", "mutations": 1 }, { "target": "aln-b-tests", "platforms": ["Linux"], "lobby": true, "description": "second", "mutations": 3 } ] },
  { "name": "Python01", "title": "Needs the Linux Python", "suites": [ { "target": "tests/made_tests.py", "platforms": ["Linux"], "description": "made" },
    { "target": "tests/ubuntubuild_tests.sh", "description": "shell" }, { "target": "tests/worker_do_migration_tests.mjs", "description": "workerd" } ] },
  { "name": "ALN-AAAAAA", "title": "One report", "gameBuilds": ["CUSA00062-1.06"], "suites": [ { "target": "aln-b-tests", "description": "second" } ] }
] }
'@
    # The stand-ins are batch files, so the copies name those; the real wsl.exe cannot be reached.
    foreach ($change in @(@('test.ps1', '$($Suite.Name).exe', '$($Suite.Name).cmd'), @('test.ps1', '"$Name.exe"', '"$Name.cmd"'), @('_linux_tests.ps1', 'wsl.exe', 'wsl.cmd'), @('release-inputs.ps1', 'wsl.exe', 'wsl.cmd'))) {
        $path = Join-Path $tree "tools\$($change[0])"
        $text = Read-Text $path
        Check ($text.Contains($change[1])) "$($change[0]) names $($change[1])"
        Write-Text $path $text.Replace($change[1], $change[2])
    }
    Write-Text (Join-Path $tree 'tools\_common.ps1') ((Read-Text (Join-Path $tree 'tools\_common.ps1')) + "`nfunction Get-ToolchainStatus { @{ Ready = `$true; Bin = '$bin' } }`n")

    $proofs = 'echo MUTATION DETECTED one ^| property: kept ^| expected: broken ^| observed: broken'
    $second = 'property: ordered ^| expected: broken ^| observed:'
    # What both platforms' stand-ins print: %1 is the scenario, %2 the target.
    Write-Text (Join-Path $bin 'suite.cmd') (@('@echo off', 'if "%~2"=="aln-b-tests" goto b', $proofs,
            "if `"%~1`"==`"survives`" (echo MUTATION SURVIVED two ^| $second kept) else if not `"%~1`"==`"forgets`" if not `"%~1`"==`"baseline`" echo MUTATION DETECTED two ^| $second broken",
            "if `"%~1`"==`"baseline`" echo MUTATION BASELINE FAILED two ^| $second not run",
            'if "%~1"=="silent" (echo every seat was kept& exit /b 0)',
            'if "%~1"=="fails" (echo FAIL: a.cpp:7: seats stay assigned& echo 9 checks, 1 failures& exit /b 1)', 'if "%~1"=="slow" exit /b 124', 'echo 10 checks, 0 failures', 'exit /b 0',
            ':b', 'echo arguments %~3', 'echo 7 checks, 0 failures', 'exit /b 0') -join "`r`n")
    function Write-Binaries { foreach ($name in 'aln-a-tests', 'aln-b-tests') { Write-Text (Join-Path $built "$name.cmd") "@echo off`r`necho $name>>`"%MARKS%\windows.txt`"`r`ncall `"$bin\suite.cmd`" `"%FAKE_WINDOWS%`" $name %*`r`n" } }
    Write-Binaries
    Write-Text (Join-Path $bin 'ninja.cmd') (@('@echo off', 'echo %*>>"%MARKS%\ninja.txt"', 'echo %* | findstr /c:" -n " >nul && goto plan', 'echo %* | findstr /r /c:" aln-[ab]-tests" >nul || exit /b 0',
            'if "%FAKE_WINDOWS%"=="broken" (echo src/made.cpp:12:5: error: unknown type name ''seat''& exit /b 1)', 'type nul >"%MARKS%\compiled"', 'exit /b 0',
            ':plan', 'if "%FAKE_WINDOWS%"=="broken" echo [1/1] Linking aln-a-tests.exe', 'if "%FAKE_WINDOWS%"=="stale" if not exist "%MARKS%\compiled" echo [1/1] Linking aln-a-tests.exe', 'exit /b 0') -join "`r`n")
    Write-Text (Join-Path $bin 'wsl.cmd') (@('@echo off', 'echo %*>>"%MARKS%\wsl.txt"', 'if "%~1"=="--list" (echo Ubuntu-24.04& if not "%FAKE_LINUX%"=="none" echo UbuntuBuild)', 'if "%~1"=="--list" exit /b 0',
            'if "%~4"=="/bin/uname" (echo Linux x86_64& exit /b 0)', 'if "%~4"=="/usr/bin/wslpath" (echo /wsl/test-linux-targets.sh& exit /b 0)',
            'shift & shift & shift & shift & shift & shift & shift & shift', 'if "%~1"=="run" goto run', 'if "%~1"=="lobby" goto run', 'if "%~1"=="nodejs" goto nodejs', 'if "%~1"=="node" goto worker', 'if "%~1"=="ready" goto ready', 'if "%~1"=="python" goto file', 'if "%~1"=="shell" goto file', 'if "%~1"=="workerd" goto file', 'set mode=%~1', ':next', 'shift', 'if "%~1"=="" goto done', 'if "%~1"=="--fetch" goto next', 'if "%~1"=="--jobs" (shift& goto next)',
            'set state=current', 'if "%~1"=="aln-a-tests" (if "%FAKE_LINUX%"=="broken" set state=missing)', 'if "%~1"=="aln-a-tests" (if "%FAKE_LINUX%"=="stale" set state=stale)', 'echo @@aln-linux %~1 %state%', 'goto next',
            ':done', 'if "%mode%"=="build" if "%FAKE_LINUX%"=="broken" (echo src/linux.cpp:3:1: error: no member named ''seat''& exit /b 1)', 'exit /b 0',
            ':run', 'echo %~3>>"%MARKS%\linux.txt"', "call `"$bin\suite.cmd`" `"%FAKE_LINUX%`" %3 %4", 'if "%~1"=="lobby" for %%i in (x y z) do echo MUTATION DETECTED %%i ^| property: kept ^| expected: broken ^| observed: broken', 'exit /b %errorlevel%',
            ':nodejs', 'if "%FAKE_LINUX%"=="nonode" if not "%~2"=="--fetch" (echo ERROR: Node.js 22.13 or later for Linux was not found: none in PATH& echo @@aln-linux nodejs missing& exit /b 1)', 'echo @@aln-linux nodejs current', 'exit /b 0',
            ':ready', 'if "%FAKE_LINUX%"=="nopython" if "%~2"=="python" (echo ERROR: the Python environment was not found& exit /b 0)', 'echo @@aln-linux %~2 current', 'exit /b 0',
            ':file', 'echo %~3>>"%MARKS%\linux.txt"', 'echo 5 checks, 0 failures', 'exit /b 0',
            ':worker', $proofs, 'echo 3 checks, 0 failures', 'echo # tests 3', 'echo # pass 3', 'echo # fail 0', 'echo # cancelled 0', 'exit /b 0') -join "`r`n")

    $logs = Join-Path $tree 'build\logs\validation'
    $repository = Join-Path $work 'tree.git'
    $historyFile = Join-Path $tree 'build\test-history\timings.json'
    $settings = @{ GIT_DIR = $repository; GIT_WORK_TREE = $tree; TEMP = $temp; TMP = $temp; MARKS = $null; PATH = "$bin;$env:PATH"; ALN_VALIDATION_ROOT = $null; ALN_TEST_ANIMATE = $null
        ALN_TEST_HISTORY = $null; ALN_TEST_PACKAGES = $null; ALN_TEST_DLC_PACKAGES = $null; FAKE_WINDOWS = $null; FAKE_LINUX = $null }
    $before = @{}
    foreach ($name in $settings.Keys) { $before[$name] = [Environment]::GetEnvironmentVariable($name) }

    # One run of the copied test.ps1. Those that need nothing of each other run several at a time (Invoke-Scenarios -Apart), each with
    # its own marks, reports and timing history.
    $script:scenarioCount = 0
    $script:ready = @{}
    $scenarioLimit = 180
    function New-Scenario([string[]]$Arguments, [string]$Windows = '', [string]$Linux = '') {
        $name = (@($Arguments) + @(if ($Windows) { "windows=$Windows" }; if ($Linux) { "linux=$Linux" })) -join ' '
        return [pscustomobject]@{ Name = $name; Arguments = $Arguments; Windows = $Windows; Linux = $Linux }
    }
    function Start-Scenario($Scenario, [bool]$Apart) {
        $script:scenarioCount++
        $marks = Join-Path $work "marks\$script:scenarioCount"
        $null = New-Item -ItemType Directory -Path $marks
        $reports = if ($Apart) { Join-Path $tree "build\logs\scenarios\$script:scenarioCount" } else { $logs }
        $timings = if ($Apart) { Join-Path $tree "build\test-history\scenario-$script:scenarioCount.json" } else { $historyFile }
        if ($Apart -and (Test-Path -LiteralPath $historyFile)) { Copy-Item -LiteralPath $historyFile -Destination $timings }
        $values = @{ MARKS = $marks; FAKE_WINDOWS = $Scenario.Windows; FAKE_LINUX = $Scenario.Linux; ALN_VALIDATION_ROOT = $(if ($Apart) { $reports }); ALN_TEST_HISTORY = $(if ($Apart) { $timings }) }
        foreach ($name in $values.Keys) { [Environment]::SetEnvironmentVariable($name, $(if ($values[$name]) { $values[$name] } else { [NullString]::Value })) }
        $info = New-Object Diagnostics.ProcessStartInfo($shell)
        $info.Arguments = (@('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $tree 'tools\test.ps1')) + $Scenario.Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
        $info.UseShellExecute = $false
        $info.RedirectStandardOutput = $info.RedirectStandardError = $true
        $info.StandardOutputEncoding = $info.StandardErrorEncoding = $utf8
        $process = [Diagnostics.Process]::Start($info)
        return [pscustomobject]@{ Scenario = $Scenario; Process = $process; Out = $process.StandardOutput.ReadToEndAsync(); Err = $process.StandardError.ReadToEndAsync(); Watch = [Diagnostics.Stopwatch]::StartNew(); Marks = $marks; Reports = $reports }
    }
    # A process can end before its output does: what it started may still hold the pipe.
    function Test-ScenarioDone($Run) { return $Run.Process.HasExited -and $Run.Out.IsCompleted -and $Run.Err.IsCompleted }
    function Read-ScenarioOutput($Run, [int]$Milliseconds) {
        if (-not ($Run.Err.Wait($Milliseconds) -and $Run.Out.Wait($Milliseconds))) {
            throw "the output of '$($Run.Scenario.Name)' is not complete: stderr read $($Run.Err.IsCompleted), stdout read $($Run.Out.IsCompleted), process ended $($Run.Process.HasExited)"
        }
        return $Run.Err.Result + $Run.Out.Result
    }
    function Complete-Scenario($Run) {
        $script:current = "'$($Run.Scenario.Name)', while its result was read"
        $seconds = $Run.Watch.Elapsed.TotalSeconds
        $late = -not (Test-ScenarioDone $Run)
        if ($late -and -not $Run.Process.HasExited) { & taskkill.exe /PID $Run.Process.Id /T /F 2>&1 | Out-Null; $null = $Run.Process.WaitForExit(5000) }
        Write-Host ('{0,6:N1} s | {1}{2}' -f $seconds, $Run.Scenario.Name, $(if ($late) { ' | stopped' }))
        Check (-not $late) "the scenario '$($Run.Scenario.Name)' ends within $scenarioLimit s"
        $text = Read-ScenarioOutput $Run 5000
        $code = if ($late) { 124 } else { $Run.Process.ExitCode }
        $Run.Process.Dispose()
        $lines = @($text -split "\r?\n" | Where-Object { $_ -and $_ -notmatch '^\d+% \|' })
        $folder = if ($lines.Count -and $lines[-1] -match '^Log: (.+)\\validation\.log$') { $Matches[1] } else { '' }
        $json = $null
        if ($folder) { $json = Read-Text (Join-Path $folder 'summary.json') | ConvertFrom-Json }
        return [pscustomobject]@{ Code = $code; Text = $text; Lines = $lines; Folder = $folder; Json = $json; Log = $(if ($folder) { Read-Text (Join-Path $folder 'validation.log') } else { '' })
            Ninja = (Read-Text (Join-Path $Run.Marks 'ninja.txt')); Wsl = (Read-Text (Join-Path $Run.Marks 'wsl.txt')); Compiled = (Test-Path -LiteralPath (Join-Path $Run.Marks 'compiled')); Wrote = (Test-Path -LiteralPath $Run.Reports)
            Ran = @{ Windows = (Read-Text (Join-Path $Run.Marks 'windows.txt')); Linux = (Read-Text (Join-Path $Run.Marks 'linux.txt')) } }
    }
    function Invoke-Scenarios([object[]]$Scenarios, [switch]$Apart) {
        $waiting = New-Object 'System.Collections.Generic.Queue[object]'
        foreach ($scenario in $Scenarios) { $waiting.Enqueue($scenario) }
        $running = @()
        $encoding = [Console]::OutputEncoding
        $preference = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        try {
            [Console]::OutputEncoding = $utf8
            while ($waiting.Count -or $running.Count) {
                while ($waiting.Count -and $running.Count -lt 4) { $running += Start-Scenario $waiting.Dequeue() ([bool]$Apart) }
                $ended = @($running | Where-Object { (Test-ScenarioDone $_) -or $_.Watch.Elapsed.TotalSeconds -ge $scenarioLimit })
                foreach ($run in $ended) {
                    $running = @($running | Where-Object { $_ -ne $run })
                    $script:ready[$run.Scenario.Name] = Complete-Scenario $run
                }
                if (-not $ended.Count) { Start-Sleep -Milliseconds 50 }
            }
        } finally {
            foreach ($run in $running) { & taskkill.exe /PID $run.Process.Id /T /F 2>&1 | Out-Null }
            [Console]::OutputEncoding = $encoding
            $ErrorActionPreference = $preference
        }
    }
    function Invoke-Runner([string[]]$Arguments, [string]$Windows = '', [string]$Linux = '') {
        $scenario = New-Scenario $Arguments $Windows $Linux
        if (-not $script:ready.ContainsKey($scenario.Name)) { Invoke-Scenarios @($scenario) }
        $run = $script:ready[$scenario.Name]
        $script:ready.Remove($scenario.Name)
        $script:current = "'$($scenario.Name)': exit code $($run.Code), $(@($run.Lines).Count) output lines"
        return $run
    }
    function Get-Statuses($Run) { return @($Run.Json.suites | ForEach-Object { $_.status }) -join ' ' }

    function Invoke-MadeFailure { throw (New-Object IndexOutOfRangeException 'made') }
    $caught = try { Invoke-MadeFailure } catch { $_ }
    $report = @(Get-FailureReport $caught "'made': exit code 1, 0 output lines") -join "`n"
    Check ($report.Contains('UNEXPECTED System.IndexOutOfRangeException: made') -and $report -match 'issue_selection_tests\.ps1 \| line [1-9]\d*, column [1-9]\d* \| function Invoke-MadeFailure' -and
        $report.Contains("last scenario 'made': exit code 1, 0 output lines")) "an unexpected exception is located: $report"

    # A program that ends while another one it started keeps its output open until released, 30 s at most.
    $held = Join-Path $work 'held'
    $null = New-Item -ItemType Directory -Path $held
    Write-Text (Join-Path $held 'late.cmd') (@('@echo off', 'for /l %%i in (1,1,30) do if not exist "%~dp0release" ping -n 2 127.0.0.1 >nul', 'echo late') -join "`r`n")
    Write-Text (Join-Path $held 'early.cmd') (@('@echo off', 'start "" /b cmd /d /c "%~dp0late.cmd"', 'echo early') -join "`r`n")
    $info = New-Object Diagnostics.ProcessStartInfo($env:ComSpec, "/d /c `"$(Join-Path $held 'early.cmd')`"")
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $info.RedirectStandardOutput = $info.RedirectStandardError = $true
    $process = [Diagnostics.Process]::Start($info)
    $run = [pscustomobject]@{ Scenario = [pscustomobject]@{ Name = 'held output' }; Process = $process; Marks = $held; Reports = (Join-Path $held 'reports')
        Out = $process.StandardOutput.ReadToEndAsync(); Err = $process.StandardError.ReadToEndAsync(); Watch = [Diagnostics.Stopwatch]::StartNew() }
    try {
        Check ($process.WaitForExit(20000) -and -not (Test-ScenarioDone $run)) 'a run whose output is still coming is not done'
        $said = try { $null = Read-ScenarioOutput $run 100; '' } catch { "$_" }
        Check ($said -like "*'held output' is not complete*") "and missing output is reported, never read as empty: $said"
    } finally { Write-Text (Join-Path $held 'release') '' }
    while (-not (Test-ScenarioDone $run) -and $run.Watch.Elapsed.TotalSeconds -lt 60) { Start-Sleep -Milliseconds 50 }
    $run = Complete-Scenario $run
    Check ($run.Lines -contains 'early' -and $run.Lines -contains 'late') "then all of it is read: $($run.Text)"

    try {
        & git init --bare --quiet $repository
        & git config --file (Join-Path $repository 'config') core.bare false
        foreach ($name in $settings.Keys) { [Environment]::SetEnvironmentVariable($name, $settings[$name]) }

        # Nothing is run, built or written for a list, an unknown issue or a contradiction.
        $refused = @(@('5'), 'no test is registered for issue #5'), @(@('26', '-Filter', 'aln-a'), 'cannot be used together'), @(@('26', '-Release'), 'cannot be used together'), @(@('26', '-Build', '-NoBuild'), 'cannot be used together'), @(@('GPU'), 'Issue'), @(@('0'), 'Issue'), @(@('26,5'), 'no test is registered for issue #5'), @(@('26,,27'), 'Issue'), @(@('26,27', '-Filter', 'aln-a'), 'cannot be used together')
        Invoke-Scenarios -Apart (@(New-Scenario '-Issue', '26', '-List'
                foreach ($case in $refused) { New-Scenario (@('-Issue') + $case[0]) }
                foreach ($typed in '26,29', '29,26', '29,26,29') { New-Scenario '-Issue', $typed, '-List' }
                New-Scenario '-Filter', 'issue #26', '-List'
                New-Scenario '-Filter', 'crashes01', '-List'
                New-Scenario '-Filter', 'Crashes01', '-Release'))
        $run = Invoke-Runner @('-Issue', '26', '-List')
        $listed = @($run.Lines | Where-Object { $_ -match '^  aln-' } | ForEach-Object { ($_ -replace '\)\s.*$', ')').Trim() }) -join '|'
        Check ($run.Code -eq 0 -and $run.Lines[0] -eq 'Issue #26: Stand-in' -and $listed -eq 'aln-a-tests (Windows)|aln-b-tests --part (Windows)|aln-a-tests (Linux)|aln-b-tests --part (Linux)' -and $run.Lines[-1] -eq '4 suites') "-List names the suites of both platforms and no other: $($run.Text)"
        $quiet = -not $run.Ninja -and -not $run.Wsl -and -not $run.Ran.Windows -and -not $run.Wrote
        foreach ($case in $refused) {
            $run = Invoke-Runner (@('-Issue') + $case[0])
            Check ($run.Code -ne 0 -and $run.Text.Contains($case[1])) "-Issue $($case[0] -join ' ') is refused with its reason: $($run.Text)"
            $quiet = $quiet -and -not $run.Ninja -and -not $run.Wsl -and -not $run.Ran.Windows -and -not $run.Wrote
        }
        $lists = @(foreach ($typed in '26,29', '29,26', '29,26,29') { $run = Invoke-Runner @('-Issue', $typed, '-List'); $quiet = $quiet -and -not $run.Ninja -and -not $run.Wsl -and -not $run.Wrote; $run.Lines -join "`n" })
        Check (@($lists | Select-Object -Unique).Count -eq 1 -and $lists[0] -match '(?m)^Issue #26: Stand-in\nIssue #29: Shares$' -and $lists[0] -match 'aln-a-tests \(Windows\)\s+\[#26 #29\] first' -and $lists[0] -match 'aln-b-tests --part \(Linux\)\s+\[#26\] second' -and $lists[0].EndsWith('6 suites')) "several issues list their union once, whatever the order: $($lists[0])"
        Check ($quiet -and -not (Test-Path -LiteralPath $logs)) 'and none of these runs, builds or writes anything'

        # The runs others are compared with come first, one after another.
        foreach ($seed in (New-Scenario '-Issue', '26' 'stale'), (New-Scenario '-Issue', '29,26,29'), (New-Scenario '-Filter', 'crashes01' 'stale')) { Invoke-Scenarios @($seed) }
        $programs = @(@('PASS', 'echo 10 checks, 0 failures'), @('FAIL', 'echo log tests passed'), @('FAIL', 'echo 0 checks, 0 failures'), @('NOT RUN', "echo skipped CUSA00062-1.06: not prepared`r`necho 0 checks, 0 failures"),
            @('PASS', "echo skipped CUSA00062-1.06: not prepared`r`necho 4 checks, 0 failures"), @('FAIL', "echo 10 checks, 0 failures`r`nexit /b 3"), @('FAIL', "echo FAIL: seats stay assigned`r`necho 10 checks, 1 failures"), @('FAIL', "echo the first part`r`nexit /b -1073741819"))
        foreach ($place in -1..($programs.Count - 1)) {
            $folder = Join-Path $tree $(if ($place -lt 0) { 'build\empty' } else { "build\program-$place" })
            $null = New-Item -ItemType Directory -Path (Join-Path $folder 'bin')
            Write-Text (Join-Path $folder 'build.ninja') "# stand-in`n"
            if ($place -ge 0) { Write-Text (Join-Path $folder 'bin\aln-log-tests.cmd') "@echo off`r`n$($programs[$place][1])`r`n" }
        }
        Invoke-Scenarios -Apart (@(New-Scenario '-Issue', '26', '-NoBuild'
                New-Scenario '-Issue', '26', '-NoBuild' 'stale' 'stale'
                New-Scenario '-Issue', '27', '-NoBuild', '-BuildDir', 'build\empty'
                New-Scenario '-Issue', '26', '-Detail' '' 'fails'
                foreach ($pair in @('fails', 'slow'), @('baseline', 'survives'), @('forgets', ''), @('silent', 'silent'), @('', 'none'), @('', 'broken'), @('broken', '')) { New-Scenario '-Issue', '26' $pair[0] $pair[1] }
                foreach ($place in 0..($programs.Count - 1)) { New-Scenario '-Filter', 'aln-log-tests', '-NoBuild', '-BuildDir', "build\program-$place" }
                foreach ($pair in @('stale', ''), @('stale', 'nonode'), @('', 'none')) { New-Scenario '-Filter', 'League01' $pair[0] $pair[1] }
                New-Scenario '-Filter', 'League01', '-Build' '' 'nonode'
                New-Scenario '-Filter', 'Python01'
                New-Scenario '-Filter', 'Python01' '' 'nopython'
                New-Scenario '-Issue', '28', '-Build', '-Jobs', '2'
                New-Scenario '-Issue', '28', '-SkipGameData'
                New-Scenario '-Issue', '26,29', '-NoBuild' '' 'fails'
                New-Scenario '-Issue', '27,26' 'fails'
                foreach ($linux in 'survives', 'broken', 'none') { New-Scenario '-Issue', '26,27' '' $linux }
                New-Scenario '-Issue', '27,28'
                New-Scenario '-Filter', 'Crashes01', '-NoBuild' '' 'survives'
                New-Scenario '-Filter', 'Crashes01' '' 'none'
                New-Scenario '-Filter', 'ALN-AAAAAA'))

        # Both platforms pass: three lines, one report.
        $run = Invoke-Runner @('-Issue', '26') 'stale'
        Check ($run.Code -eq 0 -and ($run.Lines[0..1] -join '|') -ceq 'PASS  Issue #26 | Windows PASS | Linux PASS|Checks 34 | Mutations 4/4' -and $run.Lines.Count -eq 3 -and $run.Lines[2] -ceq "Log: $logs\run_001\validation.log") "a passing issue is three lines, with the whole path: $($run.Text)"
        Check ((Get-Statuses $run) -eq 'PASS PASS PASS PASS' -and $run.Json.totals.checks -eq 34 -and $run.Json.totals.suites -eq 4 -and $run.Json.totals.mutations -eq 4) 'the checks of each platform are counted once'
        Check ((@($run.Json.platforms | ForEach-Object { "$($_.name) $($_.result)" }) -join '|') -eq 'Windows PASS|Linux PASS' -and (@($run.Json.suites | ForEach-Object { $_.platform }) -join ' ') -eq 'Windows Windows Linux Linux' -and $run.Json.selection.issue -eq 26 -and @($run.Json.suites[2].mutations).Count -eq 2 -and $run.Json.suites[2].mutations[1].id -eq 'two') 'summary.json has the platform and the counter-proofs of each suite'
        $builds = @($run.Ninja -split "\r?\n" | Where-Object { $_ -match ' aln-[ab]-tests' -and $_ -notmatch ' -n ' })
        Check ($builds.Count -eq 1 -and $builds[0] -match ' aln-a-tests$' -and $run.Wsl -match '(?m)/bin/bash /wsl/test-linux-targets\.sh build aln-a-tests aln-b-tests\s*$' -and $run.Wsl -match 'test-linux-targets\.sh run 900 aln-b-tests --part' -and $run.Wsl -notmatch 'Ubuntu-24|--fetch') "only the targets of the issue are built, on Windows only the stale one: $($run.Ninja) $($run.Wsl)"
        Check ($run.Log.Contains('DETECTED two | ordered | expected: broken | observed: broken') -and $run.Log.Contains('arguments --part') -and $run.Log -match '004 aln-b-tests --part \(Linux\) \| PASS \| \S+ \| exit code 0 \| 7 checks' -and (Read-Text (Join-Path $run.Folder 'summary.txt')).Contains('Mutations       4 of 4 detected')) 'the log has the output, the platforms and the counter-proofs'
        Check (@(Get-ChildItem -LiteralPath (Join-Path $run.Folder 'suites')).Count -eq 4) 'and each suite of each platform its own'

        # -NoBuild compiles nothing on either side, and nothing that is not current runs.
        $run = Invoke-Runner @('-Issue', '26', '-NoBuild')
        Check ($run.Code -eq 0 -and $run.Lines[0] -ceq 'PASS  Issue #26 | Windows PASS | Linux PASS' -and $run.Wsl -match 'sh check aln-a-tests aln-b-tests' -and $run.Wsl -notmatch 'sh build' -and -not $run.Compiled) "-NoBuild runs current binaries: $($run.Text)"
        Check ($run.Log.Contains('Previous comparable run:')) 'and is compared with the last run of the same issue'
        $run = Invoke-Runner @('-Issue', '26', '-NoBuild') 'stale' 'stale'
        Check ($run.Code -eq 1 -and $run.Lines[0] -ceq 'FAIL  Issue #26 | Windows FAIL | Linux FAIL' -and (Get-Statuses $run) -eq 'FAIL PASS FAIL PASS' -and $run.Json.suites[0].reason -like '*older than its sources*' -and $run.Json.suites[2].reason -like 'the Linux binary is older than its sources*') "a stale binary fails on both: $($run.Text)"
        Check ($run.Ran.Windows -notmatch 'aln-a-tests' -and $run.Ran.Linux -notmatch 'aln-a-tests' -and $run.Wsl -notmatch 'sh build' -and -not $run.Compiled) 'and neither is run nor built'
        $run = Invoke-Runner @('-Issue', '27', '-NoBuild', '-BuildDir', 'build\empty')
        Check ($run.Code -eq 1 -and $run.Lines[0] -ceq 'FAIL  Issue #27 | Windows FAIL | Linux PASS' -and $run.Json.suites[0].reason -like 'no test binary*') "a missing Windows binary fails its platform: $($run.Text)"

        # A failure of either platform, a time limit and a counter-proof nobody noticed each fail the issue.
        $run = Invoke-Runner @('-Issue', '26', '-Detail') '' 'fails'
        Check ($run.Code -eq 1 -and $run.Text.Contains('FAIL  Issue #26 | Windows PASS | Linux FAIL') -and $run.Text.Contains('Failed  aln-a-tests (Linux)') -and $run.Json.failures[0].reason -eq 'a.cpp:7: seats stay assigned' -and $run.Text.Contains('arguments --part')) "a Linux failure fails the issue, and -Detail shows the output: $($run.Text)"
        $run = Invoke-Runner @('-Issue', '26') 'fails' 'slow'
        Check ($run.Code -eq 1 -and $run.Lines[0] -ceq 'FAIL  Issue #26 | Windows FAIL | Linux FAIL' -and (Get-Statuses $run) -eq 'FAIL PASS TIMEOUT PASS') "a Windows failure and a Linux time limit are told apart: $($run.Text)"
        $run = Invoke-Runner @('-Issue', '26') 'baseline' 'survives'
        Check ($run.Code -eq 1 -and (Get-Statuses $run) -eq 'FAIL PASS FAIL PASS' -and $run.Lines -contains 'Reason  counter-proof two: SURVIVED, ordered' -and $run.Json.suites[2].exitCode -eq 0 -and $run.Log.Contains('SURVIVED two')) "a surviving counter-proof fails a suite that ended with 0: $($run.Text)"
        Check ($run.Lines -contains 'Reason  counter-proof two: BASELINE FAILED, ordered' -and $run.Lines -contains 'Checks 34 | Mutations 2/4 (1 survived, 1 baseline failed)' -and $run.Json.suites[0].mutations[1].outcome -eq 'BASELINE FAILED') "and so does one whose check already fails without the mistake: $($run.Text)"
        Check ((Read-Text (Join-Path $run.Folder 'summary.txt')).Contains('Mutations       2 of 4 detected | BASELINE FAILED 1 | SURVIVED 1')) 'the summary tells them apart'
        $run = Invoke-Runner @('-Issue', '26') 'forgets'
        Check ($run.Code -eq 1 -and $run.Lines -contains 'Reason  only 1 of 2 counter-proofs ran' -and $run.Lines -contains 'Checks 34 | Mutations 3/4 (1 not executed)') "so does one that did not run: $($run.Text)"

        # A program that ends with 0 and never says that it checked anything has not passed, on either platform.
        $run = Invoke-Runner @('-Issue', '26') 'silent' 'silent'
        Check ($run.Code -eq 1 -and (Get-Statuses $run) -eq 'FAIL PASS FAIL PASS' -and $run.Json.suites[0].reason -eq 'exit code 0, but no check was reported' -and $run.Json.suites[2].reason -eq $run.Json.suites[0].reason) "a silent program fails on both: $($run.Text)"
        $program = Join-Path $built 'aln-log-tests.cmd'
        $rules = Join-Path $tree 'tools\_validation.ps1'
        $rule = Read-Text $rules
        foreach ($place in 0..($programs.Count - 1)) {
            $case = $programs[$place]
            $run = Invoke-Runner @('-Filter', 'aln-log-tests', '-NoBuild', '-BuildDir', "build\program-$place")
            Check ((Get-Statuses $run) -ceq $case[0] -and $run.Code -eq $(if ($case[0] -eq 'PASS') { 0 } else { 1 })) "'$($case[1])' is $($case[0]): $($run.Text)"
        }
        $condition = "if (`$Kind -in 'exe', 'hle', 'linux' -and `$Checks -le 0) {"
        Check ($rule.Contains($condition)) 'the rule is found'
        Write-Text $rules $rule.Replace($condition, 'if ($false) {')
        Write-Text $program "@echo off`r`necho log tests passed`r`n"
        $run = Invoke-Runner @('-Filter', 'aln-log-tests', '-NoBuild')
        Check ((Get-Statuses $run) -ceq 'PASS') "counter-proof: without the rule the silent program passes: $($run.Text)"
        Write-Text $rules $rule
        Remove-Item -LiteralPath $program

        # Linux that cannot run is not validated, whatever Windows did.
        $run = Invoke-Runner @('-Issue', '26') '' 'none'
        Check ($run.Code -eq 1 -and $run.Lines[0] -ceq 'FAIL  Issue #26 | Windows PASS | Linux NOT VALIDATED' -and $run.Lines -contains 'Failed  Linux' -and $run.Lines -contains 'Not run  2 suites') "without UbuntuBuild the issue does not pass: $($run.Text)"
        Check ((Get-Statuses $run) -eq 'PASS PASS NOT RUN NOT RUN' -and $run.Json.totals.failures -eq 1 -and $run.Json.suites[2].reason -like 'WSL distribution UbuntuBuild does not exist*' -and $run.Wsl -notmatch 'exec') 'for one reason, and no other distribution is used'

        # Suites that need the Node.js of Linux: looked for before anything is built.
        $run = Invoke-Runner @('-Filter', 'League01') 'stale'
        Check ($run.Code -eq 0 -and ($run.Lines[0..1] -join '|') -ceq 'PASS  League01 | Windows PASS | Linux PASS|Checks 30 | Mutations 8/8' -and (Get-Statuses $run) -eq 'PASS PASS PASS PASS') "with Node.js they run: $($run.Text)"
        Check ($run.Wsl -match '(?s)sh nodejs\s.*sh build aln-a-tests aln-b-tests\s.*sh node 900 server/lobby/test/sample\.test\.js\s.*sh lobby 900 aln-b-tests' -and $run.Wsl -notmatch '--fetch') "and it is asked for first, without the network: $($run.Wsl)"
        $run = Invoke-Runner @('-Filter', 'League01') 'stale' 'nonode'
        Check ($run.Code -eq 1 -and $run.Lines[0] -ceq 'FAIL  League01 | Windows PASS | Linux NOT VALIDATED' -and (Get-Statuses $run) -eq 'PASS PASS NOT RUN NOT RUN') "without it the platform is not validated: $($run.Text)"
        Check ($run.Lines -contains 'Failed  Node.js in UbuntuBuild' -and $run.Lines -contains 'Reason  Node.js 22.13 or later for Linux was not found: none in PATH; one run with -Build prepares it' -and $run.Json.totals.failures -eq 1 -and $run.Log.Contains('/bin/bash /wsl/test-linux-targets.sh nodejs --fetch')) "for one reason, with the way to prepare it: $($run.Text)"
        Check ($run.Wsl -match 'sh build aln-a-tests\s' -and $run.Wsl -notmatch 'sh build[^\r\n]* aln-b-tests' -and $run.Wsl -notmatch 'sh (node|lobby) ') "what cannot run is not built, the rest still is: $($run.Wsl)"
        Check ($run.Lines -contains 'Checks 20 | Mutations 4/8 (4 not executed)' -and $run.Json.totals.mutationsExpected -eq 8 -and $run.Json.totals.mutationsExecuted -eq 4 -and $run.Json.totals.mutationsNotExecuted -eq 4 -and $run.Json.totals.mutations -eq 4 -and $run.Json.suites[2].mutationsExpected -eq 1) "and its counter-proofs are missing in the count: $($run.Text)"
        $summary = Read-Text (Join-Path $run.Folder 'summary.txt')
        Check ($summary.Contains('expected 8 | executed 4 | detected 4 | survived 0 | baseline failed 0 | not executed 4 | infrastructure failures 0') -and $summary.Contains('0 of 3 counter-proofs detected')) "the summary tells each kind apart: $summary"
        $run = Invoke-Runner @('-Filter', 'League01', '-Build') '' 'nonode'
        Check ($run.Code -eq 0 -and $run.Wsl -match 'sh nodejs --fetch') "-Build may prepare it: $($run.Text)"
        $run = Invoke-Runner @('-Filter', 'League01') '' 'none'
        Check ($run.Code -eq 1 -and $run.Json.totals.failures -eq 1 -and $run.Lines -contains 'Failed  Linux' -and (Get-Statuses $run) -eq 'PASS NOT RUN NOT RUN NOT RUN') "no Linux at all stays one problem: $($run.Text)"

        # The Python of Linux is looked at before any suite, and a missing one names what prepares it.
        $run = Invoke-Runner @('-Filter', 'Python01')
        Check ($run.Code -eq 0 -and (Get-Statuses $run) -eq 'PASS PASS PASS' -and $run.Wsl -match '(?s)sh ready python\s.*sh python \d+ tests/made_tests\.py\s.*sh shell \d+ tests/ubuntubuild_tests\.sh\s.*sh workerd \d+ tests/worker_do_migration_tests\.mjs') "Python, shell and workerd files run in Linux: $($run.Wsl) $($run.Text)"
        $run = Invoke-Runner @('-Filter', 'Python01') '' 'nopython'
        Check ($run.Code -eq 1 -and (Get-Statuses $run) -eq 'NOT RUN PASS PASS' -and $run.Lines -contains 'Failed  Python in UbuntuBuild' -and $run.Log.Contains('packaging/linux/test-deps.sh --wrangler') -and $run.Wsl -notmatch 'sh python ') "without it the Python suites do not run, and the command that prepares it is given: $($run.Text)"

        # A target that does not build is one failure, and its suite is not run.
        $run = Invoke-Runner @('-Issue', '26') '' 'broken'
        Check ($run.Code -eq 1 -and $run.Lines[0] -ceq 'FAIL  Issue #26 | Windows PASS | Linux FAIL' -and $run.Lines -contains 'Failed  build of the Linux test targets' -and $run.Lines -contains 'Reason  src/linux.cpp:3: no member named ''seat''') "a Linux compile error has its file and line: $($run.Text)"
        Check ((Get-Statuses $run) -eq 'PASS PASS NOT BUILT PASS' -and $run.Json.totals.failures -eq 1 -and $run.Ran.Linux -notmatch 'aln-a-tests') 'and is counted once'
        $run = Invoke-Runner @('-Issue', '26') 'broken'
        Check ($run.Code -eq 1 -and $run.Lines[0] -ceq 'FAIL  Issue #26 | Windows FAIL | Linux PASS' -and (Get-Statuses $run) -eq 'NOT BUILT PASS PASS PASS' -and $run.Json.failures[0].reason -like 'src/made.cpp:12:*') "and so has a Windows one: $($run.Text)"

        $run = Invoke-Runner @('-Issue', '28', '-Build', '-Jobs', '2')
        Check ($run.Ninja -match '-j 2 aln-b-tests' -and $run.Wsl -match 'sh build --jobs 2 --fetch aln-b-tests') "-Build and -Jobs reach both platforms: $($run.Ninja) $($run.Wsl)"
        Check ($run.Code -eq 1 -and $run.Lines -contains 'Failed  prepared game builds' -and $run.Log.Contains('game\prepared\CUSA00062-1.06\stream.dat')) "a missing game build of the issue is a failure: $($run.Text)"
        $run = Invoke-Runner @('-Issue', '28', '-SkipGameData')
        Check ($run.Code -eq 0) "unless -SkipGameData says so: $($run.Text)"

        # Several issues: one run and one report, and each issue fails only by its own suites.
        function Get-Results($Run) { return @($Run.Json.issues | ForEach-Object { "#$($_.number) $($_.result) $(@($_.platforms | ForEach-Object { $_.result }) -join '/') $($_.passed)/$(@($_.suites).Count) $($_.checks) $($_.mutationsDetected)/$($_.mutations)" }) -join ' | ' }
        $run = Invoke-Runner @('-Issue', '29,26,29')
        Check ($run.Code -eq 0 -and $run.Lines[0] -ceq 'PASS  Issues #26, #29 | Windows PASS | Linux PASS' -and (Get-Statuses $run) -eq 'PASS PASS PASS PASS PASS PASS' -and $run.Json.totals.checks -eq 48 -and $run.Json.totals.mutations -eq 4) "a shared suite runs and counts once: $($run.Text)"
        Check ((Get-Results $run) -eq '#26 PASS PASS/PASS 4/4 34 4/4 | #29 PASS PASS/PASS 4/4 34 4/4' -and (@($run.Json.selection.issues) -join ' ') -eq '26 29' -and $null -eq $run.Json.selection.issue) "and belongs to both: $(Get-Results $run)"
        Check (@($run.Ran.Windows -split "\r?\n" | Where-Object { $_ -match 'aln-a-tests' }).Count -eq 1 -and @($run.Ran.Linux -split "\r?\n" | Where-Object { $_ -match 'aln-a-tests' }).Count -eq 1 -and $run.Log.Contains('arguments --part')) 'one program with other arguments runs for each'
        $summary = Read-Text (Join-Path $run.Folder 'summary.txt')
        Check ($summary.Contains('PASS  #29 | Windows PASS | Linux PASS | 4/4 suites | 34 checks | Mutations 4/4') -and $summary.Contains('PASS  shared by several | Windows PASS | Linux PASS | 2/2 suites | 20 checks | Mutations 4/4') -and @(Get-ChildItem -LiteralPath (Join-Path $run.Folder 'suites')).Count -eq 6) "the one report has each issue and what they share: $summary"
        $run = Invoke-Runner @('-Issue', '26,29', '-NoBuild') '' 'fails'
        Check ($run.Code -eq 1 -and $run.Wsl -notmatch 'sh build' -and (Get-Results $run) -eq '#26 FAIL PASS/FAIL 3/4 33 4/4 | #29 FAIL PASS/FAIL 3/4 33 4/4' -and $run.Json.totals.failures -eq 1 -and $run.Log.Contains('Previous comparable run:')) "a shared failure fails both and is counted once: $($run.Text)"
        $run = Invoke-Runner @('-Issue', '27,26') 'fails'
        Check ($run.Code -eq 1 -and $run.Lines[0] -ceq 'FAIL  Issues #26, #27 | Windows FAIL | Linux PASS' -and (Get-Results $run) -eq '#26 FAIL FAIL/PASS 3/4 33 4/4 | #27 PASS PASS/PASS 2/2 14 0/0') "a failure of one issue leaves the other passed: $($run.Text)"
        $run = Invoke-Runner @('-Issue', '26,27') '' 'survives'
        Check ($run.Code -eq 1 -and (Get-Results $run) -eq '#26 FAIL PASS/FAIL 3/4 34 3/4 | #27 PASS PASS/PASS 2/2 14 0/0' -and $run.Lines -contains 'Reason  counter-proof two: SURVIVED, ordered') "so does a surviving counter-proof: $($run.Text)"
        $run = Invoke-Runner @('-Issue', '26,27') '' 'broken'
        Check ($run.Code -eq 1 -and (Get-Results $run) -eq '#26 FAIL PASS/FAIL 3/4 24 2/2 | #27 PASS PASS/PASS 2/2 14 0/0') "and a target that does not build: $($run.Text)"
        $run = Invoke-Runner @('-Issue', '26,27') '' 'none'
        Check ($run.Code -eq 1 -and $run.Lines[0] -ceq 'FAIL  Issues #26, #27 | Windows PASS | Linux NOT VALIDATED' -and (Get-Results $run) -eq '#26 FAIL PASS/NOT VALIDATED 2/4 17 2/2 | #27 FAIL PASS/NOT VALIDATED 1/2 7 0/0') "no issue passes on one platform alone: $($run.Text)"
        $run = Invoke-Runner @('-Issue', '27,28')
        Check ($run.Code -eq 1 -and (Get-Results $run) -eq '#27 PASS PASS/PASS 2/2 14 0/0 | #28 FAIL PASS/PASS 2/2 14 0/0' -and $run.Lines -contains 'Failed  prepared game builds') "a missing game build fails the issue that needs it: $($run.Text)"

        $files = @(Get-ChildItem -LiteralPath (Split-Path $historyFile) -Filter '*.json' | ForEach-Object {
                $data = Read-Text $_.FullName | ConvertFrom-Json
                [pscustomobject]@{ Name = $_.BaseName; Suites = @($data.suites.PSObject.Properties | ForEach-Object { $_.Name })
                    Runs = @($data.runs.PSObject.Properties | ForEach-Object { $key = $_.Name; @($_.Value) | ForEach-Object { $key } }) }
            })
        $seeds = 'issue=26|4 suites', 'issue=26+29|6 suites', 'filter=Crashes01|4 suites'
        $selections = $seeds + @('issue=27+28|2 suites', 'issue=28|2 suites', 'issue=28|2 suites [no game data]', 'filter=League01|4 suites', 'filter=Python01|3 suites', 'filter=ALN-AAAAAA|2 suites', 'filter=aln-log-tests|1 suites')
        $timed = 'aln-a-tests (Windows)', 'aln-a-tests (Linux)', 'aln-b-tests --part (Windows)', 'aln-b-tests --part (Linux)', 'tests\made_tests.py (Linux)', 'tests\ubuntubuild_tests.sh (Linux)', 'tests\worker_do_migration_tests.mjs (Linux)'
        $problems = @(Get-HistoryProblems $files $selections $seeds $timed)
        Check ($problems.Count -eq 0) "each selection and platform has its own history: $($problems -join '; ')"

        $python = 'filter=Python01|3 suites'
        $own = @($files | Where-Object { $_.Name -cne 'timings' -and $_.Runs -ccontains $python } | ForEach-Object { $_.Name })[0]
        $changed = { param([scriptblock]$Change) @($files | ForEach-Object { $file = [pscustomobject]@{ Name = $_.Name; Runs = $_.Runs; Suites = $_.Suites }; & $Change $file; $file }) }
        $harmed = @(
            @((& $changed { param($file) $file.Runs = @($file.Runs | Where-Object { $_ -cne $python }) }), "no history of $python"),
            @((& $changed { param($file) if ($file.Name -ceq 'timings') { $file.Runs = @($file.Runs | Where-Object { $_ -cne $seeds[0] }) } }), "the shared file lost $($seeds[0])"),
            @((& $changed { param($file) if ($file.Name -ceq $own) { $file.Runs = @($file.Runs | Where-Object { $_ -cne $seeds[0] }) } }), "$own lost the seeded $($seeds[0])"),
            @((& $changed { param($file) if ($file.Name -ceq $own) { $file.Runs = @($file.Runs) + 'filter=League01|4 suites' } }), "$own records more than its own run"),
            @((& $changed { param($file) if ($file.Name -ceq $own) { $file.Runs = @($file.Runs) + $python } }), "$own records more than its own run"),
            @((& $changed { param($file) if ($file.Name -ceq 'timings') { $file.Runs = @($file.Runs) + 'issue=99|1 suites' } }), 'unexpected history of issue=99|1 suites'),
            @((& $changed { param($file) $file.Suites = @($file.Suites | ForEach-Object { $_ -replace ' \(Linux\)$' }) }), 'suite without a platform: aln-a-tests'))
        foreach ($case in $harmed) {
            $problems = @(Get-HistoryProblems $case[0] $selections $seeds $timed)
            Check ($problems -ccontains $case[1]) "a lost or mixed history is noticed: $($case[1]): $($problems -join '; ')"
        }

        # -Filter still selects by text in the whole table, and never the Linux half.
        $run = Invoke-Runner @('-Filter', 'issue #26', '-List')
        Check ($run.Code -eq 0 -and $run.Lines[-1] -eq '2 suites' -and $run.Text -notmatch '\(Linux\)|\(Windows\)' -and $run.Text.Contains('aln-issue26-trace-tests')) "-Filter is unchanged: $($run.Text)"

        # A registered name runs on both platforms with the rules of an issue.
        $run = Invoke-Runner @('-Filter', 'crashes01', '-List')
        $listed = @($run.Lines | Where-Object { $_ -match '^  aln-' } | ForEach-Object { ($_ -replace '\)\s.*$', ')').Trim() }) -join '|'
        Check ($run.Code -eq 0 -and $run.Lines[0] -eq 'Crashes01: Stand-in reports' -and $listed -eq 'aln-a-tests (Windows)|aln-b-tests --part (Windows)|aln-a-tests (Linux)|aln-b-tests --part (Linux)' -and -not $run.Ninja -and -not $run.Wsl) "a report's name lists its suites on both platforms: $($run.Text)"
        $run = Invoke-Runner @('-Filter', 'crashes01') 'stale'
        Check ($run.Code -eq 0 -and ($run.Lines[0..1] -join '|') -ceq 'PASS  Crashes01 | Windows PASS | Linux PASS|Checks 34 | Mutations 4/4' -and $run.Lines.Count -eq 3 -and $run.Json.selection.kind -eq 'report' -and $run.Json.selection.report -ceq 'Crashes01' -and $run.Json.totals.mutations -eq 4) "and passes as one, with its counter-proofs: $($run.Text)"
        $builds = @($run.Ninja -split "\r?\n" | Where-Object { $_ -match ' aln-[ab]-tests' -and $_ -notmatch ' -n ' })
        Check ($builds.Count -eq 1 -and $builds[0] -match ' aln-a-tests$' -and $run.Wsl -match 'sh build aln-a-tests aln-b-tests' -and $run.Wsl -notmatch '--fetch') "building only its own targets: $($run.Ninja) $($run.Wsl)"
        $run = Invoke-Runner @('-Filter', 'Crashes01', '-NoBuild') '' 'survives'
        Check ($run.Code -eq 1 -and $run.Lines[0] -ceq 'FAIL  Crashes01 | Windows PASS | Linux FAIL' -and $run.Wsl -notmatch 'sh build' -and $run.Log.Contains('Previous comparable run:')) "a surviving counter-proof fails it: $($run.Text)"
        $run = Invoke-Runner @('-Filter', 'Crashes01') '' 'none'
        Check ($run.Code -eq 1 -and $run.Lines[0] -ceq 'FAIL  Crashes01 | Windows PASS | Linux NOT VALIDATED') "and so does a missing Linux: $($run.Text)"
        $run = Invoke-Runner @('-Filter', 'ALN-AAAAAA')
        Check ($run.Code -eq 1 -and $run.Lines[0] -ceq 'FAIL  ALN-AAAAAA | Windows PASS | Linux PASS' -and $run.Lines -contains 'Failed  prepared game builds') "a missing game build of the report is a failure: $($run.Text)"
        $run = Invoke-Runner @('-Filter', 'Crashes01', '-Release')
        Check ($run.Code -ne 0 -and $run.Text.Contains('cannot be used together') -and -not $run.Ninja -and -not $run.Wsl) "-Release is another run: $($run.Text)"

        Check ($script:ready.Count -eq 0) "every run made ahead was looked at: $($script:ready.Keys -join ', ')"
        $everything = @(Get-ChildItem -LiteralPath (Split-Path $logs) -Recurse -File | ForEach-Object { Read-Text $_.FullName }) -join "`n"
        Check (-not $everything.Contains($work)) 'no report names this folder'
    } finally { foreach ($name in $before.Keys) { [Environment]::SetEnvironmentVariable($name, $before[$name]) } }
} catch {
    $original = $_
    try { Get-FailureReport $original $script:current | ForEach-Object { Write-Host $_ } } catch { Write-Host "the failure could not be described: $_" }
    throw $original
} finally {
    Remove-TestTempDirectory $fixture
}

Write-Host ('{0,6:N1} s | whole test' -f $clock.Elapsed.TotalSeconds)
Write-Host "$script:checks checks, $script:failures failed"
exit $(if ($script:failures) { 1 } else { 0 })
