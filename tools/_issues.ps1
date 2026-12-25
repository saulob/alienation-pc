# The issue registry (issues.json) and the suites tools\test.ps1 -Issue runs for one or several issues. An issue is found by
# its number only, never by text. Works in Windows PowerShell 5.1 and 7.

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

function Read-IssueRegistry([string]$Path) {
    try { $data = [IO.File]::ReadAllText($Path) | ConvertFrom-Json } catch { throw "tools\issues.json cannot be read: $($_.Exception.Message)" }
    $records = @{}
    foreach ($record in @(Get-IssueField $data 'issues' @())) {
        $number = "$(Get-IssueField $record 'number')"
        if ($number -notmatch '^[1-9]\d{0,5}$') { throw "tools\issues.json: '$number' is not an issue number" }
        if ($records.ContainsKey([int]$number)) { throw "tools\issues.json registers issue #$number twice" }
        $records[[int]$number] = $record
    }
    return $records
}

# One suite for each platform, target and arguments, Windows first.
function Get-RegisteredIssue([string]$Path, [int]$Number) {
    $records = Read-IssueRegistry $Path
    if (-not $records.ContainsKey($Number)) {
        $known = @($records.Keys | Sort-Object | ForEach-Object { "#$_" }) -join ', '
        throw "no test is registered for issue #$Number (registered: $(if ($known) { $known } else { 'none' })); nothing was run"
    }
    $record = $records[$Number]
    $platforms = 'Windows', 'Linux'
    $suites = New-Object System.Collections.Generic.List[object]
    $seen = @{}
    foreach ($platform in $platforms) {
        foreach ($row in @(Get-IssueField $record 'suites' @())) {
            $target = "$(Get-IssueField $row 'target')"
            if ($target -cnotmatch '^aln-[a-z0-9-]+-tests$') { throw "tools\issues.json, issue #${Number}: '$target' is not a test target" }
            $on = @(Get-IssueField $row 'platforms' $platforms)
            if (-not $on.Count -or @($on | Where-Object { $platforms -notcontains $_ }).Count) { throw "tools\issues.json, issue #${Number}: $target runs on '$($on -join ', ')'" }
            $arguments = @(Get-IssueField $row 'arguments' @())
            $key = (@($platform, $target) + $arguments) -join "`n"
            if ($on -notcontains $platform -or $seen.ContainsKey($key)) { continue }
            $seen[$key] = $true
            $suites.Add([pscustomobject]@{
                    Platform = $platform; Target = $target; Arguments = $arguments; Description = "$(Get-IssueField $row 'description')"
                    MinChecks = [int](Get-IssueField $row 'minChecks' 1); Mutations = [int](Get-IssueField $row 'mutations' 0)
                })
        }
    }
    if (-not $suites.Count) { throw "issue #$Number has no suite in tools\issues.json; nothing was run" }
    return [pscustomobject]@{ Number = $Number; Title = "$(Get-IssueField $record 'title')"; GameBuilds = @(Get-IssueField $record 'gameBuilds' @()); Suites = $suites.ToArray() }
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
                    $seen[$key] = [pscustomobject]@{ Platform = $platform; Target = $suite.Target; Arguments = $suite.Arguments; Description = $suite.Description; MinChecks = 0; Mutations = 0; Issues = @() }
                    $suites.Add($seen[$key])
                }
                $seen[$key].MinChecks = [Math]::Max($seen[$key].MinChecks, $suite.MinChecks)
                $seen[$key].Mutations = [Math]::Max($seen[$key].Mutations, $suite.Mutations)
                $seen[$key].Issues += $issue.Number
            }
        }
    }
    return [pscustomobject]@{ Issues = $issues; GameBuilds = @($issues | ForEach-Object { $_.GameBuilds } | Sort-Object -Unique); Suites = $suites.ToArray() }
}
