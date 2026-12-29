# Contract of tools\test.ps1: it parses, takes every path from the repository, runs from any folder, and reports what
# npm, a missing npm and a missing build folder do. The gate runs in child PowerShell processes with -List, or with -Filter
# on the one Worker suite and a stand-in npm in a temporary folder owned by this test. No game, launcher, window, audio,
# compiler or network is involved.
[CmdletBinding()]
param()

$root = Split-Path -Parent $PSScriptRoot
$gate = Join-Path $root 'tools\test.ps1'
$shell = (Get-Process -Id $PID).Path
$workerSuite = 'server\lobby (npm test)'
. (Join-Path $root 'tools\_git_paths.ps1')

$script:checks = 0
$script:failures = 0
function Check([bool]$Passed, [string]$Name) {
    $script:checks++
    if (-not $Passed) {
        $script:failures++
        Write-Host "FAIL: $Name" -ForegroundColor Red
    }
}

# The timing history and the reports of these runs go to this test's folder. Text is what the terminal shows, Log the whole
# validation.log. The output is redirected, so nothing is redrawn unless ALN_TEST_ANIMATE says so.
$script:gateRuns = 0
function Invoke-Gate([string[]]$Arguments, [string]$Path = $env:PATH, [string]$WorkDir = $root, [hashtable]$Environment = @{}) {
    $script:gateRuns++
    $reports = Join-Path $work "reports-$script:gateRuns"
    $settings = @{ PATH = $Path; ALN_TEST_HISTORY = (Join-Path $work 'history.json'); ALN_TEST_ANIMATE = $null; ALN_VALIDATION_ROOT = $reports }
    foreach ($name in $Environment.Keys) { $settings[$name] = $Environment[$name] }
    $saved = @{}
    foreach ($name in $settings.Keys) { $saved[$name] = [Environment]::GetEnvironmentVariable($name) }
    Push-Location -LiteralPath $WorkDir
    try {
        foreach ($name in $settings.Keys) { [Environment]::SetEnvironmentVariable($name, $settings[$name]) }
        $text = & $shell -NoProfile -ExecutionPolicy Bypass -File $gate @Arguments *>&1 | Out-String
        $code = $LASTEXITCODE
        $file = Join-Path $reports 'run_001\validation.log'
        $log = if (Test-Path -LiteralPath $file) { [IO.File]::ReadAllText($file) } else { '' }
        return [pscustomobject]@{ Code = $code; Text = $text; Log = $log; Reports = $reports }
    } finally {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name]) }
        Pop-Location
    }
}

function New-StandInNpm([string]$Folder, [string[]]$Lines, [int]$Code) {
    New-Item -ItemType Directory -Force -Path $Folder | Out-Null
    $body = @('@echo off') + ($Lines | ForEach-Object { "echo $_" }) + "exit /b $Code"
    Set-Content -LiteralPath (Join-Path $Folder 'npm.cmd') -Value $body -Encoding ascii
}

. (Join-Path $PSScriptRoot 'support\test_temp_dir.ps1')
$fixture = New-TestTempDirectory 'aln-gate-tests' $root
$work = $fixture.Path
try {

    $errors = $null
    $text = Get-Content -Raw -LiteralPath $gate
    [void][System.Management.Automation.Language.Parser]::ParseInput($text, [ref]$null, [ref]$errors)
    Check ($errors.Count -eq 0) 'tools\test.ps1 parses'
    Check ($text -notmatch '(?m)^[^#\r\n]*\b[A-Za-z]:\\\\?[A-Za-z]') 'no drive-letter path in the gate'
    Check ($text.Replace('DEBUG_SAULO', '') -notmatch '(?i)saulo') 'no person in the gate'
    Check ($text -notmatch '(?i)\b(Set-Location|Push-Location|Pop-Location)\b|^\s*cd\s') 'the gate never changes the caller''s folder'
    Check ($text.Contains("Invoke-Process 'npm' @('test')")) 'the Worker suite is the package''s own npm test'
    Check ($text -notmatch '(?i)\bwrangler\s+(deploy|publish|secret)|build\.ps1\s+-Run|\bgit\s+(push|fetch|pull|clone)\b') 'the gate deploys, runs and fetches nothing'
    Check ($text -match 'if \(\$Build\) \{\s+Sync-GpuDependencies') 'only -Build fetches the video core dependencies'

    $argumentLine = [regex]::Match($text, '(?m)^\s*\$arguments = (.*)$').Groups[1].Value
    Check ($argumentLine -eq '@()' -and $text -notmatch '\$arguments = if \(') 'a test binary without Args gets no arguments, not an empty one'
    $fromRoot = Invoke-Gate @('-List')
    $absolute = Invoke-Gate @('-List') $env:PATH $work
    Check ($fromRoot.Code -eq 0 -and $absolute.Code -eq 0) '-List works from the repository root and from another folder'
    Check ($fromRoot.Text -eq $absolute.Text) 'the suites do not depend on the caller''s folder'
    Check ($fromRoot.Text.Contains($workerSuite) -and $fromRoot.Text.Contains('Worker protection wiring')) 'the Worker suite and its wiring check are listed'
    Check ($fromRoot.Text.Contains('==> DLC') -and $fromRoot.Text.Contains('aln-addon-install-tests') -and
           $fromRoot.Text.Contains('aln-content-tests (no DLC)') -and $fromRoot.Text.Contains('aln-content-tests (1 DLC)') -and
           $fromRoot.Text.Contains('aln-content-tests (256 DLC)') -and $fromRoot.Text.Contains('aln-content-tests (queue full)')) 'the DLC group and all runtime variants are listed'
    Check ($fromRoot.Text.Contains('tests\gate_tests.ps1') -and $fromRoot.Text.Contains('repository hygiene')) 'the gate checks itself and the repository'

    $listed = Invoke-Gate @('-Filter', 'ValidationRunner', '-List')
    Check ($listed.Code -eq 0 -and $listed.Text.Contains('tests\progress_tests.ps1') -and $listed.Text.Contains('tests\validation_tests.ps1') -and $listed.Text.Contains('tests\gate_tests.ps1') -and
           $listed.Text -notmatch '(?m)^\s+(aln-|server)') 'the filter ValidationRunner selects the tests of this script and no test binary'
    Check (-not (Test-Path -LiteralPath $listed.Reports) -and -not (Test-Path -LiteralPath $fromRoot.Reports)) '-List writes no report'

    $failing = Join-Path $work 'failing'
    New-StandInNpm $failing @('simulated failing tests') 1
    $run = Invoke-Gate @('-Filter', $workerSuite) "$failing;$env:PATH"
    Check ($run.Code -ne 0 -and $run.Text -match '(?m)^FAIL  0/1 suites' -and $run.Log.Contains('simulated failing tests')) 'a failing npm test fails the gate and its output is in the log'

    $passing = Join-Path $work 'passing'
    New-StandInNpm $passing @('# tests 7', '# pass 7', '# fail 0', '# cancelled 0') 0
    $run = Invoke-Gate @('-Filter', $workerSuite) "$passing;$env:PATH"
    Check ($run.Code -eq 0 -and $run.Text -match '(?m)^PASS  1/1 suites \| 7 checks' -and $run.Text -notmatch '# pass 7' -and $run.Log.Contains('# pass 7')) 'a passing npm test passes the gate with its count, and only the log has its output'

    $lying = Join-Path $work 'lying'
    New-StandInNpm $lying @('# tests 7', '# pass 5', '# fail 2', '# cancelled 0') 0
    $run = Invoke-Gate @('-Filter', $workerSuite) "$lying;$env:PATH"
    Check ($run.Code -ne 0) 'a report with failed tests fails the gate even when npm exits 0'

    $node = Get-Command node -ErrorAction SilentlyContinue
    $git = Get-Command git -ErrorAction SilentlyContinue

    # A NUL-delimited Git path list keeps a Unicode name that plain ls-files quotes, a space and a newline.
    if ($git) {
        $pathsRepo = Join-Path $work 'unicode-paths'
        $pathsGit = Join-Path $work 'unicode-paths.git'
        New-Item -ItemType Directory -Path $pathsRepo -ErrorAction Stop | Out-Null
        & git init --bare --quiet $pathsGit 2>&1 | Out-Null
        $gitOptions = @('-c', 'core.bare=false', "--git-dir=$pathsGit", "--work-tree=$pathsRepo")
        $latin = 'unicod' + [char]0x00e9 + '-' + [char]0x00e7 + [char]0x00e3 + 'o.txt'
        $cjk = ([char]0x6d4b).ToString() + [char]0x8bd5 + '-' + [char]::ConvertFromUtf32(0x1f680) + '.md'
        $names = @('plain.txt', 'space name.txt', $latin, $cjk)
        foreach ($name in $names) { [IO.File]::WriteAllText((Join-Path $pathsRepo $name), $name) }
        & git @gitOptions add -A 2>&1 | Out-Null
        $listed = Get-GitPaths $pathsRepo ($gitOptions + @('ls-files'))
        Check ($listed.Code -eq 0) 'git ls-files -z succeeds'
        Check (@($names | Where-Object { $listed.Paths -notcontains $_ }).Count -eq 0) 'Git paths keep Unicode and spaces exactly'
        $plain = @(& git @gitOptions -c core.quotePath=true ls-files 2>$null)
        Check (@($plain | Where-Object { $_ -match '^".*"$' }).Count -gt 0) 'plain ls-files quotes a Unicode path'
        $extra = 'untracked space-' + [char]0x6d4b + [char]0x8bd5 + '.txt'
        [IO.File]::WriteAllText((Join-Path $pathsRepo $extra), 'x')
        $untracked = Get-GitPaths $pathsRepo ($gitOptions + @('ls-files', '--others', '--exclude-standard'))
        Check ($untracked.Code -eq 0 -and $untracked.Paths -contains $extra) 'an untracked Unicode name survives the path list'
        $parsed = @(ConvertFrom-GitPathList ('plain.txt' + [char]0 + 'space name.txt' + [char]0 + 'line' + [char]10 + 'break.txt' + [char]0))
        Check ($parsed.Count -eq 3 -and $parsed[2] -eq ('line' + [char]10 + 'break.txt')) 'NUL delimiting keeps a newline inside a name'
    }

    if ($node -and $git -and (Split-Path $node.Source) -ne (Split-Path $git.Source)) {
        $bare = "$(Split-Path $git.Source);$env:SystemRoot\System32"
        $run = Invoke-Gate @('-Filter', $workerSuite) $bare
        Check ($run.Code -ne 0 -and $run.Text -match 'Node\.js 22\.13 or later was not found') 'a missing Node.js is reported with how to install it'
    }

    $run = Invoke-Gate @('-Filter', 'aln-log-tests', '-BuildDir', (Join-Path $work 'no-build'))
    Check ($run.Code -ne 0 -and $run.Text.Contains('.\tools\test.ps1 -Build') -and $run.Text.Contains('Failed  aln-log-tests')) 'a missing build folder fails the C++ suite with the command that fixes it'
    Check ($text -notmatch 'New-NotRun') 'no C++ suite is reported as NOT RUN for want of its program'
    $run = Invoke-Gate @('-Filter', 'aln-no-such-suite-tests')
    Check ($run.Code -ne 0 -and $run.Text.Contains("No suite matches 'aln-no-such-suite-tests'") -and $run.Text -notmatch 'Exception|property') 'a filter that matches no suite fails with a plain message'

    # A stand-in build folder whose manifest, like CMake's with CONFIGURE_DEPENDS globs, has an always dirty regeneration
    # edge that does nothing. Its test binary is the real one; "building" it copies the real one again (copy), does nothing
    # although ninja succeeds (noop) or fails (fail). A second target must never be built by a run that does not select it.
    $realBinary = Join-Path $root 'build\cmake\clang64\bin\aln-log-tests.exe'
    $ninja = Get-Command ninja -ErrorAction SilentlyContinue
    if (-not $ninja) {
        $toolchainNinja = 'C:\msys64\clang64\bin\ninja.exe'
        if (Test-Path -LiteralPath $toolchainNinja) { $ninja = [pscustomobject]@{ Source = $toolchainNinja } }
    }
    if (-not ((Test-Path -LiteralPath $realBinary) -and $ninja)) { Write-Host 'skipped: aln-log-tests.exe is not built or ninja is not installed, so the build scenarios were not checked' }
    if ((Test-Path -LiteralPath $realBinary) -and $ninja) {
        function New-StandInBuild([string]$Name, [bool]$WithBinary, [bool]$Stale, [string]$Make = 'copy') {
            $folder = Join-Path $work $Name
            New-Item -ItemType Directory -Force -Path (Join-Path $folder 'bin') | Out-Null
            $command = switch ($Make) {
                'copy' { "cmd /c copy /b /y `"$realBinary`" `$dest >nul" }
                'noop' { 'cmd /c rem' }
                'fail' { 'cmd /c echo stand-in compiler error && exit 1' }
            }
            Set-Content -LiteralPath (Join-Path $folder 'build.ninja') -Encoding ascii -Value @(
                'rule RERUN', '  command = cmd /c rem', '  description = Re-running CMake...', '  generator = 1', '  restat = 1',
                'rule MAKE', "  command = $command", '  description = Linking $out', '  generator = 1',
                'build build.ninja: RERUN force', 'build force: phony',
                'build bin/aln-log-tests.exe: MAKE source.txt', '  dest = bin\aln-log-tests.exe', 'build aln-log-tests: phony bin/aln-log-tests.exe',
                'build bin/aln-other-tests.exe: MAKE source.txt', '  dest = bin\aln-other-tests.exe', 'build aln-other-tests: phony bin/aln-other-tests.exe')
            $source = Join-Path $folder 'source.txt'
            Set-Content -LiteralPath $source -Value 'source' -Encoding ascii
            (Get-Item -LiteralPath $source).LastWriteTime = [datetime]'2000-01-01'
            if ($WithBinary) {
                $binary = Join-Path $folder 'bin\aln-log-tests.exe'
                Copy-Item -LiteralPath $realBinary -Destination $binary
                (Get-Item -LiteralPath $binary).LastWriteTime = $(if ($Stale) { [datetime]'1999-01-01' } else { [datetime]'2001-01-01' })
            }
            return $folder
        }
        $passed = '(?m)^\s+aln-log-tests\s+PASS\s'
        $built = 'Building 1 test target\(s\) incrementally: aln-log-tests'

        $current = New-StandInBuild 'current' $true $false
        $dry = & $ninja.Source -C $current -n -k 0 aln-log-tests 2>&1 | Out-String
        Check ($dry.Contains('Re-running CMake') -and -not ($dry -match '(?m)^\[\d+/\d+\].*aln-log-tests')) 'the stand-in reproduces a dry run that only shows the CMake regeneration'
        $run = Invoke-Gate @('-Filter', 'aln-log-tests', '-BuildDir', $current)
        Check ($run.Code -eq 0 -and $run.Log -match $passed -and $run.Text -notmatch 'Not run') 'a current binary runs although the dry run only shows the CMake regeneration'
        Check ($run.Log.Contains('All 1 selected test binaries are current') -and $run.Log -notmatch $built) 'a current binary is not built again'
        Check ([IO.File]::GetLastWriteTime((Join-Path $current 'bin\aln-log-tests.exe')).Year -eq 2001) 'a current binary is left untouched'
        Check (-not (Test-Path -LiteralPath (Join-Path $current 'build.plan.ninja'))) 'the gate leaves no plan file behind'
        Check ($run.Text -notmatch "`r(?!`n)" -and $run.Text -notmatch '\x1b' -and @($run.Text -split "\r?\n" | Where-Object { $_ }).Count -le 4) 'redirected output is a few plain lines, nothing redrawn'
        Check ($run.Log.Contains('Slowest suites') -and $run.Log.Contains('Building test targets: nothing to build') -and -not $run.Text.Contains('Slowest')) 'the timing in the log names the build time and the slowest suites'

        $missing = New-StandInBuild 'missing' $false $false
        $run = Invoke-Gate @('-Filter', 'aln-log-tests', '-BuildDir', $missing, '-NoBuild')
        Check ($run.Code -ne 0 -and $run.Text.Contains('no test binary') -and $run.Text.Contains('.\tools\test.ps1 -Build') -and $run.Text -notmatch 'Not run') '-NoBuild: a missing test binary fails the gate and names -Build'
        Check (-not (Test-Path -LiteralPath (Join-Path $missing 'bin\aln-log-tests.exe'))) '-NoBuild compiles nothing'

        $run = Invoke-Gate @('-List', '-BuildDir', $missing)
        Check ($run.Code -eq 0 -and -not (Test-Path -LiteralPath (Join-Path $missing 'bin\aln-log-tests.exe'))) '-List builds nothing'

        $run = Invoke-Gate @('-Filter', 'aln-log-tests', '-BuildDir', $missing)
        Check ($run.Code -eq 0 -and $run.Log -match $built -and $run.Log -match $passed) 'a missing test binary is built, then run'
        Check (-not (Test-Path -LiteralPath (Join-Path $missing 'bin\aln-other-tests.exe'))) 'only the selected test targets are built'

        $stale = New-StandInBuild 'stale' $true $true
        $run = Invoke-Gate @('-Filter', 'aln-log-tests', '-BuildDir', $stale, '-NoBuild')
        Check ($run.Code -ne 0 -and $run.Text.Contains('older than its sources') -and $run.Text.Contains('.\tools\test.ps1 -Build')) '-NoBuild: a binary older than its sources fails the gate and names -Build'
        $run = Invoke-Gate @('-Filter', 'aln-log-tests', '-BuildDir', $stale)
        Check ($run.Code -eq 0 -and $run.Log -match $built -and $run.Log -match $passed) 'a binary older than its sources is rebuilt, then run'
        Check ([IO.File]::GetLastWriteTime((Join-Path $stale 'bin\aln-log-tests.exe')).Year -gt 2001) 'the rebuilt binary is the new one'

        $broken = New-StandInBuild 'broken' $true $true 'fail'
        $run = Invoke-Gate @('-Filter', 'aln-log-tests', '-BuildDir', $broken)
        Check ($run.Code -ne 0 -and $run.Text.Contains('Failed  build of the test targets') -and $run.Log.Contains('stand-in compiler error')) 'a build failure fails the gate, with the compiler output in the log'
        Check ($run.Log.Contains('did not build, so its old binary was not run') -and $run.Text.Contains('Not built  1 suite') -and $run.Log -notmatch $passed -and $run.Log -notmatch '\d+ checks, 0 failures') 'the old binary of a target that did not build is never run'

        $empty = New-StandInBuild 'empty' $false $false 'noop'
        $run = Invoke-Gate @('-Filter', 'aln-log-tests', '-BuildDir', $empty)
        Check ($run.Code -ne 0 -and $run.Text.Contains('did not build')) 'a build that succeeds without a current binary still fails the suite'

        # Timing history: invalid file, then a comparable run; a forced progress area counts the selected suites.
        $history = Join-Path $work 'timings-invalid.json'
        Set-Content -LiteralPath $history -Value '{ not json' -Encoding ascii
        $run = Invoke-Gate @('-Filter', 'aln-log-tests', '-BuildDir', $current) -Environment @{ ALN_TEST_HISTORY = $history }
        Check ($run.Code -eq 0 -and $run.Log.Contains('Timing history: the file was not readable as JSON')) 'an invalid history file is reported and the run goes on'
        $saved = Get-Content -Raw -LiteralPath $history | ConvertFrom-Json
        Check ($null -ne $saved.suites.'aln-log-tests' -and $saved.schema -eq 1) 'the run replaces it with a valid history'
        $run = Invoke-Gate @('-Filter', 'aln-log-tests', '-BuildDir', $current) -Environment @{ ALN_TEST_HISTORY = $history; ALN_TEST_ANIMATE = '1' }
        Check ($run.Code -eq 0 -and $run.Log.Contains('Previous comparable run:')) 'the second identical run is compared with the first'
        Check ($run.Text -match 'Running    aln-log-tests' -and $run.Text.Contains('0/1 | PASS 0 | FAIL 0')) 'a forced progress area names the suite and the selected count'
    }
} finally {
    Remove-TestTempDirectory $fixture
}

Write-Host "$script:checks checks, $script:failures failed"
exit $(if ($script:failures) { 1 } else { 0 })
