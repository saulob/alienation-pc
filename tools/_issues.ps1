# The issue registry (issues.json) and the suites tools\test.ps1 -Issue runs for one issue. An issue is found by its number
# only, never by text. Works in Windows PowerShell 5.1 and 7.

function Get-IssueField($Record, [string]$Name, $Default = $null) {
    $property = $Record.PSObject.Properties[$Name]
    if ($property -and $null -ne $property.Value) { return $property.Value }
    return $Default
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
