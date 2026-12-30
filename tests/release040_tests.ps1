# What makes version 0.4.0 a release, before anything is packaged: the one version source, the names the packagers and the
# release checker derive from it, the public release notes and the README, and the release contract. The packages
# themselves are checked by tools\test.ps1 -Release. Nothing is built, packaged, downloaded or launched.
[CmdletBinding()]
param()

$root = Split-Path -Parent $PSScriptRoot
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $root 'tools\_common.ps1')

$script:checks = 0
$script:failures = 0
function Check([bool]$Passed, [string]$Name) {
    $script:checks++
    if (-not $Passed) {
        $script:failures++
        Write-Host "FAIL: $Name" -ForegroundColor Red
    }
}
function Read-Source([string]$Relative) { Get-Content -LiteralPath (Join-Path $root $Relative) -Raw -Encoding UTF8 }

$version = '0.4.0'
$files = @{
    Cmake = Read-Source 'CMakeLists.txt'
    Notes = Read-Source "docs\releases\v$version.md"
    Readme = Read-Source 'README.md'
}

# The version the packaging script itself would read: its own pattern, applied to the CMake project.
function Get-PackagerVersion([string]$Script, [string]$Cmake) {
    $pattern = [regex]::Match((Read-Source $Script), "-notmatch '([^']*alienation_pc VERSION[^']*)'").Groups[1].Value
    if (-not $pattern -or $Cmake -notmatch $pattern) { return '' }
    return $Matches[1]
}

function Get-ReleaseProblems($Sources) {
    $problems = New-Object System.Collections.Generic.List[string]
    $declared = @([regex]::Matches($Sources.Cmake, '(?m)^project\(alienation_pc VERSION ([0-9]+\.[0-9]+\.[0-9]+)'))
    if ($declared.Count -ne 1 -or $declared[0].Groups[1].Value -ne $version) { $problems.Add('cmake version') }
    foreach ($packager in 'tools\package.ps1', 'tools\package-release.ps1') {
        if ((Get-PackagerVersion $packager $Sources.Cmake) -ne $version) { $problems.Add("packager version: $packager") }
    }

    $notes = $Sources.Notes
    if ($notes -notmatch "\A# Alienation PC v$([regex]::Escape($version))\r?\n") { $problems.Add('notes title') }
    foreach ($heading in 'Highlights', 'Updating from v0.3.0', 'Known limitations', 'Credits') {
        if ($notes -notmatch "(?m)^## $([regex]::Escape($heading))\s*$") { $problems.Add("notes section: $heading") }
    }
    foreach ($text in "AlienationPC-v$version-windows-x64.zip", "AlienationPC-v$version-x86_64.AppImage", 'No game files',
        '@pekostu78', 'https://github.com/saulob/alienation-pc/pull/29', 'https://github.com/saulob/alienation-pc/pull/30') {
        if (-not $notes.Contains($text)) { $problems.Add("notes text: $text") }
    }
    if ($notes -cmatch '\bALN-[A-Z0-9]{6}\b') { $problems.Add('private report id in the notes') }
    if ($notes -match '(?i)\b(claude|chatgpt|anthropic|openai|copilot|llm|prompt engineering)\b') { $problems.Add('tool credit in the notes') }
    if ($notes -match '(?i)\b[a-z]:\\|/home/|/mnt/[a-z]/|VisualStudio') { $problems.Add('local path in the notes') }
    if ($notes -match '[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}') { $problems.Add('email address in the notes') }

    if (-not $Sources.Readme.Contains("**v$version is the current release** (see [docs/releases/v$version.md](docs/releases/v$version.md))")) {
        $problems.Add('readme status')
    }
    return , $problems.ToArray()
}

$problems = Get-ReleaseProblems $files
Check ($problems.Count -eq 0) "release $version`: $($problems -join '; ')"

# Each mistake has to be noticed, or the check above proves nothing.
$mistakes = @(
    @{ File = 'Cmake'; Old = "VERSION $version"; New = 'VERSION 0.3.0'; Found = 'cmake version' }
    @{ File = 'Notes'; Old = '## Known limitations'; New = '## Limits'; Found = 'notes section: Known limitations' }
    @{ File = 'Notes'; Old = '## Updating from v0.3.0'; New = '## Updating'; Found = 'notes section: Updating from v0.3.0' }
    @{ File = 'Notes'; Old = '@pekostu78'; New = '@someone'; Found = 'notes text: @pekostu78' }
    @{ File = 'Notes'; Old = '## Credits'; New = "ALN-ABC123`n## Credits"; Found = 'private report id in the notes' }
    @{ File = 'Notes'; Old = '## Credits'; New = "Written with Claude.`n## Credits"; Found = 'tool credit in the notes' }
    @{ File = 'Notes'; Old = '## Credits'; New = "D:\Games\alienation`n## Credits"; Found = 'local path in the notes' }
    @{ File = 'Notes'; Old = '## Credits'; New = "someone@example.com`n## Credits"; Found = 'email address in the notes' }
    @{ File = 'Readme'; Old = "**v$version is the current release**"; New = '**v0.3.0 is the current release**'; Found = 'readme status' }
)
foreach ($mistake in $mistakes) {
    $changed = $files.Clone()
    $changed[$mistake.File] = $changed[$mistake.File].Replace($mistake.Old, $mistake.New)
    Check ($changed[$mistake.File] -cne $files[$mistake.File] -and (Get-ReleaseProblems $changed) -contains $mistake.Found) `
        "a release with this mistake is noticed: $($mistake.Found)"
}

$zipPattern = [regex]::Match((Read-Source 'tools\check-release-folder.ps1'), "\`$leaf -match '(\^\(AlienationPC[^']*)'").Groups[1].Value
Check ($zipPattern -ne '' -and "AlienationPC-v$version-windows-x64.zip" -match $zipPattern) 'the release checker takes the ZIP name of this version'
Check ((Read-Source 'docs\releases\v0.3.0.md') -match '\A# Alienation PC v0\.3\.0\r?\n') 'the notes of 0.3.0 are kept'

# The labels the notes tell players to look for are the ones the launcher shows.
$launcher = (Read-Source 'launcher\launcher.cpp') + (Read-Source 'src\aln_frame_rate_choice.h')
foreach ($label in 'Mouse Aiming', '30 FPS (Original)', '60 FPS') {
    Check ($files.Notes.Contains($label) -and $launcher.Contains("`"$label`"")) "the notes and the launcher name $label alike"
}

$python = Get-Python
Check ($null -ne $python) 'Python is available for the release contract'
if ($python) {
    $output = & $python.Exe @($python.Args) -I -B (Join-Path $root 'tests\release_contract_tests.py') 2>&1
    $code = $LASTEXITCODE
    Check ($code -eq 0 -and "$output" -match 'release contract: version 0\.4\.0, \d+ checks, 0 failures') `
        "the release contract passes (exit $code): $($output -join ' | ')"
}

if ($script:failures) {
    Write-Host "FAILED: $script:failures of $script:checks checks" -ForegroundColor Red
    exit 1
}
Write-Host "release 0.4.0: $script:checks checks passed"
exit 0
