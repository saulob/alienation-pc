# The suites tools\test.ps1 runs for one or several issues (issues.json, -Issue) or for players' bug reports
# (bugreports.json, -Filter with a registered name). An issue is found by its number and a report by its whole name, never by
# text. Works in Windows PowerShell 5.1 and 7.

function Get-IssueField($Record, [string]$Name, $Default = $null) {
    $property = $Record.PSObject.Properties[$Name]
    if ($property -and $null -ne $property.Value) { return $property.Value }
    return $Default
}

# powershell -File hands over 25,11,23 as one text, which a number would read as 251123.
function ConvertTo-IssueNumbers([string[]]$Values) {
    $numbers = @(foreach ($part in (@($Values) -join ',').Split(',')) {
            if ($part.Trim() -notmatch '^[1-9]\d{0,5}$') { throw "-Issue takes issue numbers, one or several separated by commas (-Issue 25,11,23), not '$part'; nothing was run" }
            [int]$part.Trim()
        })
    return @($numbers | Sort-Object -Unique)
}

function Read-Registry([string]$Path) {
    try { return [IO.File]::ReadAllText($Path) | ConvertFrom-Json } catch { throw "tools\$([IO.Path]::GetFileName($Path)) cannot be read: $($_.Exception.Message)" }
}

function Read-IssueRegistry([string]$Path) {
    $data = Read-Registry $Path
    $records = @{}
    foreach ($record in @(Get-IssueField $data 'issues' @())) {
        $number = "$(Get-IssueField $record 'number')"
        if ($number -notmatch '^[1-9]\d{0,5}$') { throw "tools\issues.json: '$number' is not an issue number" }
        if ($records.ContainsKey([int]$number)) { throw "tools\issues.json registers issue #$number twice" }
        $records[[int]$number] = $record
    }
    return $records
}

# A suite is a test target, a PowerShell test script (on Windows, with every interpreter), or one test file of the lobby Worker or all of them (its npm test), which Node.js runs.
$script:WorkerTestPattern = '^server/lobby/test/[a-z0-9_]+\.test\.js$'
$script:WorkerTests = 'server/lobby/test'

$script:ScriptTestPattern = '^tests/[a-z0-9_]+_tests\.ps1$'

# Python suites run on both platforms with the project's environment; these two files run in Linux only.
$script:PythonTestPattern = '^(tests/[a-z0-9_]+_tests\.py|tools/prompts/verify_prompts\.py|scripts/feature_parity\.py)$'
$script:LinuxFileTests = @{ 'tests/ubuntubuild_tests.sh' = 'linux-shell'; 'tests/worker_do_migration_tests.mjs' = 'linux-workerd' }

function Test-PythonTarget([string]$Target) { return $Target -cmatch $script:PythonTestPattern }
function Test-FileTarget([string]$Target) { return (Test-PythonTarget $Target) -or $script:LinuxFileTests.ContainsKey($Target) }
function Test-ScriptTarget([string]$Target) { return $Target -cmatch $script:ScriptTestPattern }
function Test-WorkerTarget([string]$Target) { return $Target -cmatch $script:WorkerTestPattern -or $Target -ceq $script:WorkerTests }

function Get-RegisteredKind($Suite) {
    if (Test-WorkerTarget $Suite.Target) { if ($Suite.Platform -eq 'Linux') { return 'linux-node' } else { return 'node' } }
    if (Test-ScriptTarget $Suite.Target) { return 'script' }
    if (Test-PythonTarget $Suite.Target) { if ($Suite.Platform -eq 'Linux') { return 'linux-python' } else { return 'python' } }
    if ($script:LinuxFileTests.ContainsKey($Suite.Target)) { return $script:LinuxFileTests[$Suite.Target] }
    if ($Suite.Platform -eq 'Linux') { return 'linux' }
    if ($Suite.Lobby) { return 'hle' }
    return 'exe'
}

# One suite for each platform, target and arguments, Windows first. "lobby" gives it a development lobby of its own.
function Get-RegisteredSuites($Record, [string]$Where) {
    $platforms = 'Windows', 'Linux'
    $suites = New-Object System.Collections.Generic.List[object]
    $seen = @{}
    $prepared = @(Get-IssueField $Record 'gameBuilds' @())
    foreach ($platform in $platforms) {
        foreach ($row in @(Get-IssueField $Record 'suites' @())) {
            $target = "$(Get-IssueField $row 'target')"
            if ($target -cnotmatch '^aln-[a-z0-9-]+-tests$' -and -not (Test-WorkerTarget $target) -and -not (Test-ScriptTarget $target) -and -not (Test-FileTarget $target)) { throw "${Where}: '$target' is not a test target" }
            $on = @(Get-IssueField $row 'platforms' $(if (Test-ScriptTarget $target) { 'Windows' } elseif ($script:LinuxFileTests.ContainsKey($target)) { 'Linux' } else { $platforms }))
            if ((Test-ScriptTarget $target) -and $on -contains 'Linux') { throw "${Where}: $target runs on Windows only" }
            if ($script:LinuxFileTests.ContainsKey($target) -and $on -contains 'Windows') { throw "${Where}: $target runs on Linux only" }
            if (-not $on.Count -or @($on | Where-Object { $platforms -notcontains $_ }).Count) { throw "${Where}: $target runs on '$($on -join ', ')'" }
            $arguments = @(Get-IssueField $row 'arguments' @())
            $key = (@($platform, $target) + $arguments) -join "`n"
            $builds = @(Get-IssueField $row 'builds' @())
            $foreign = @($builds | Where-Object { $prepared -cnotcontains $_ })
            if ($foreign.Count) { throw "${Where}: $target reads '$($foreign -join ', ')', which is not in gameBuilds" }
            if ($on -notcontains $platform -or $seen.ContainsKey($key)) { continue }
            $seen[$key] = $true
            $suites.Add([pscustomobject]@{
                    Platform = $platform; Target = $target; Arguments = $arguments; Description = "$(Get-IssueField $row 'description')"
                    MinChecks = [int](Get-IssueField $row 'minChecks' $(if (Test-FileTarget $target) { 0 } else { 1 })); Mutations = [int](Get-IssueField $row 'mutations' 0)
                    Lobby = [bool](Get-IssueField $row 'lobby' $false); MinTests = [int](Get-IssueField $row 'minTests' 0); Builds = $builds
                })
        }
    }
    return $suites.ToArray()
}

function Get-RegisteredIssue([string]$Path, [int]$Number) {
    $records = Read-IssueRegistry $Path
    if (-not $records.ContainsKey($Number)) {
        $known = @($records.Keys | Sort-Object | ForEach-Object { "#$_" }) -join ', '
        throw "no test is registered for issue #$Number (registered: $(if ($known) { $known } else { 'none' })); nothing was run"
    }
    $record = $records[$Number]
    $suites = @(Get-RegisteredSuites $record "tools\issues.json, issue #$Number")
    if (-not $suites.Count) { throw "issue #$Number has no suite in tools\issues.json; nothing was run" }
    return [pscustomobject]@{ Number = $Number; Title = "$(Get-IssueField $record 'title')"; GameBuilds = @(Get-IssueField $record 'gameBuilds' @()); Suites = $suites }
}

# The suites of several issues, whatever their order: one that two of them need is there once, with the numbers of both.
function Get-RegisteredIssues([string]$Path, [int[]]$Numbers) {
    $issues = @($Numbers | Sort-Object -Unique | ForEach-Object { Get-RegisteredIssue $Path $_ })
    $suites = New-Object System.Collections.Generic.List[object]
    $seen = @{}
    foreach ($platform in 'Windows', 'Linux') {
        foreach ($issue in $issues) {
            foreach ($suite in @($issue.Suites | Where-Object { $_.Platform -eq $platform })) {
                $key = (@($platform, $suite.Target) + $suite.Arguments) -join "`n"
                if (-not $seen.ContainsKey($key)) {
                    $seen[$key] = [pscustomobject]@{ Platform = $platform; Target = $suite.Target; Arguments = $suite.Arguments; Description = $suite.Description; MinChecks = 0; Mutations = 0; Lobby = $suite.Lobby; MinTests = $suite.MinTests; Builds = @(); Issues = @() }
                    $suites.Add($seen[$key])
                }
                $seen[$key].MinChecks = [Math]::Max($seen[$key].MinChecks, $suite.MinChecks)
                $seen[$key].Mutations = [Math]::Max($seen[$key].Mutations, $suite.Mutations)
                $seen[$key].MinTests = [Math]::Max($seen[$key].MinTests, $suite.MinTests)
                $seen[$key].Lobby = $seen[$key].Lobby -or $suite.Lobby
                $seen[$key].Builds = @(@($seen[$key].Builds) + @($suite.Builds) | Select-Object -Unique)
                $seen[$key].Issues += $issue.Number
            }
        }
    }
    return [pscustomobject]@{ Issues = $issues; GameBuilds = @($issues | ForEach-Object { $_.GameBuilds } | Sort-Object -Unique); Suites = $suites.ToArray() }
}

function Read-ReportRegistry([string]$Path) {
    $records = @{}
    foreach ($record in @(Get-IssueField (Read-Registry $Path) 'reports' @())) {
        $name = "$(Get-IssueField $record 'name')"
        if ($name -notmatch '^[A-Za-z][A-Za-z0-9-]*$') { throw "tools\bugreports.json: '$name' is not a name" }
        if ($records.ContainsKey($name)) { throw "tools\bugreports.json registers $name twice" }
        $records[$name] = $record
    }
    return $records
}

# The suites registered for a bug report or a group of them; nothing when no whole name matches.
function Get-RegisteredReport([string]$Path, [string]$Name) {
    $record = (Read-ReportRegistry $Path)[$Name]
    if (-not $record) { return $null }
    $name = "$(Get-IssueField $record 'name')"
    $suites = @(Get-RegisteredSuites $record "tools\bugreports.json, $name")
    if (-not $suites.Count) { throw "$name has no suite in tools\bugreports.json; nothing was run" }
    foreach ($suite in $suites) { $suite | Add-Member -NotePropertyName Issues -NotePropertyValue @() }
    return [pscustomobject]@{ Name = $name; Title = "$(Get-IssueField $record 'title')"; Issues = @(); GameBuilds = @(Get-IssueField $record 'gameBuilds' @()); Suites = $suites }
}
