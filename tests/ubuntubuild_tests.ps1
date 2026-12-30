# UbuntuBuild integration from Windows: tools\package-release.ps1 and tools\release-inputs.ps1 on a copied tree with a fake
# wsl.exe, then tests\ubuntubuild_tests.sh (the Linux scripts) in MSYS2 or Git bash. No distribution is started, and
# nothing is built, packaged, downloaded or installed.
[CmdletBinding()]
param()

$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'tools\_common.ps1')
. (Join-Path $root 'tools\release-inputs.ps1')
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
$utf8 = New-Object Text.UTF8Encoding($false)
$hostExe = (Get-Process -Id $PID).Path

# Windows' own bash.exe starts the default WSL distribution, so only these two are used.
function Get-TestBash {
    $msys = Get-Msys2Root
    $git = Get-Command git.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    $roots = @($msys)
    if ($git) { $roots += Split-Path -Parent (Split-Path -Parent $git.Source); $roots += Split-Path -Parent $roots[-1] }
    foreach ($candidate in $roots) {
        if ($candidate -and (Test-Path -LiteralPath (Join-Path $candidate 'usr\bin\bash.exe'))) { return Join-Path $candidate 'usr\bin\bash.exe' }
    }
    return $null
}

$fixture = New-TestTempDirectory 'aln-ubuntubuild' $root
$work = $fixture.Path
$savedPath = $env:PATH
$bashRun = $null
try {
    # --- the Linux scripts, beside the checks below
    $bash = Get-TestBash
    Check ($null -ne $bash) 'MSYS2 or Git for Windows bash is installed (needed to test the Linux scripts)'
    if ($bash) {
        $bashWork = Join-Path $work 'bash'
        New-Item -ItemType Directory $bashWork | Out-Null
        $env:PATH = "$(Split-Path -Parent $bash);$savedPath"
        [IO.File]::WriteAllText((Join-Path $work 'run.sh'), 'TMPDIR=$(realpath -- "$(cygpath -u -- "$1")") exec bash "$(cygpath -u -- "$2")"', $utf8)
        $arguments = "`"$(Join-Path $work 'run.sh')`" `"$bashWork`" `"$(Join-Path $PSScriptRoot 'ubuntubuild_tests.sh')`""
        $bashRun = Start-Process -FilePath $bash -ArgumentList $arguments -NoNewWindow -PassThru `
            -RedirectStandardOutput (Join-Path $work 'bash.out') -RedirectStandardError (Join-Path $work 'bash.err')
        $null = $bashRun.Handle
        $env:PATH = $savedPath
    }

    # --- syntax
    foreach ($file in 'tools\package-release.ps1', 'tools\release-inputs.ps1', 'tools\test.ps1', 'tests\ubuntubuild_tests.ps1') {
        $errors = $null
        $null = [Management.Automation.Language.Parser]::ParseFile((Join-Path $root $file), [ref]$null, [ref]$errors)
        Check (-not @($errors).Count) "$file parses"
    }

    # --- the distribution functions
    $script:names = @("U`0b`0u`0n`0t`0u`0B`0u`0i`0l`0d`0", "`0", 'Other')
    $script:answer = 'Linux x86_64'
    $script:code = 0
    $script:calls = @()
    function wsl.exe() {
        $script:calls += , @($args)
        $global:LASTEXITCODE = $script:code
        if ($args[0] -eq '--list') { return $script:names }
        return $script:answer
    }
    Check ((Get-WslDistroNames) -join '|' -eq 'UbuntuBuild|Other') 'the UTF-16 list of distributions is read'
    Check ($null -eq (Get-WslDistroProblem 'UbuntuBuild')) 'an existing distribution that starts is accepted'
    $problem = Get-WslDistroProblem 'Ubuntu'
    Check ($problem -like 'WSL distribution Ubuntu does not exist*ci-deps.sh*') 'a missing distribution is named, without matching a longer name'
    $script:names = @('Other')
    $script:calls = @()
    $problem = Get-WslDistroProblem 'UbuntuBuild'
    Check ($problem -like 'WSL distribution UbuntuBuild does not exist*ub-doctor*' -and $script:calls.Count -eq 1) 'without UbuntuBuild its setup is explained and nothing is started'
    $script:code = 1
    $script:answer = 'Catastrophic failure'
    Check ((Get-WslDistroProblem 'Other') -like 'WSL distribution Other is not usable (Catastrophic failure)*') 'a distribution that does not start is told apart from a missing one'
    Check ((ConvertTo-WslPath 'Other' $work) -eq '') 'a path that cannot be converted is empty'
    Remove-Item function:wsl.exe

    # --- tools\package-release.ps1 on a copied tree
    $tree = Join-Path $work ("Aliena{0}{1}o {2}{3} tree" -f [char]0xE7, [char]0xE3, [char]0x65E5, [char]0x672C)
    foreach ($folder in 'tools', 'patches\appimage-runtime') { New-Item -ItemType Directory -Force (Join-Path $tree $folder) | Out-Null }
    foreach ($file in '_common.ps1', 'release-inputs.ps1', 'package-release.ps1') { Copy-Item -LiteralPath (Join-Path $root "tools\$file") (Join-Path $tree 'tools') }
    [IO.File]::WriteAllText((Join-Path $tree 'CMakeLists.txt'), "project(alienation_pc VERSION 9.9.9 LANGUAGES C CXX)`n", $utf8)
    $reviewed = Join-Path $work 'reviewed'
    [IO.File]::WriteAllText($reviewed, 'reviewed runtime', $utf8)
    $pin = (Get-FileHash -LiteralPath $reviewed -Algorithm SHA256).Hash.ToLowerInvariant()
    [IO.File]::WriteAllText((Join-Path $tree 'patches\appimage-runtime\baseline.env'), "RUNTIME_SHA256=$pin`n", $utf8)
    [IO.File]::WriteAllText((Join-Path $work 'artifact.ps1'), @'
function Write-Artifact([string]$Name) {
    $file = Join-Path $env:FAKE_TREE "dist\$Name"
    [IO.File]::WriteAllText($file, $Name)
    [IO.File]::WriteAllText("$file.sha256", "$((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant())  $Name`n")
}
function Write-Call([object[]]$Call) { [IO.File]::AppendAllText($env:FAKE_LOG, ((@($Call) | ForEach-Object { "<$_>" }) -join '') + "`n") }
'@, $utf8)
    [IO.File]::WriteAllText((Join-Path $tree 'tools\package.ps1'), @'
. $env:FAKE_ARTIFACT
Write-Call (@('package.ps1') + $args)
if ($env:FAKE_WINDOWS_EXIT) { exit [int]$env:FAKE_WINDOWS_EXIT }
Write-Artifact 'AlienationPC-v9.9.9-windows-x64.zip'
exit 0
'@, $utf8)
    # Runs in the child's global scope; the child's PATH has no wsl.exe, so the real one cannot be reached.
    [IO.File]::WriteAllText((Join-Path $work 'wsl.ps1'), @'
. $env:FAKE_ARTIFACT
function global:wsl.exe() {
    Write-Call $args
    $global:LASTEXITCODE = 0
    if ($args[0] -eq '--list') { return $env:FAKE_DISTROS -split ',' }
    switch ($args[3]) {
        '/bin/uname' {
            if ($env:FAKE_UNUSABLE) { $global:LASTEXITCODE = 1; return 'cannot start' }
            return 'Linux x86_64'
        }
        '/usr/bin/wslpath' { return $args[6].Replace($env:FAKE_TREE, '/wsl/tree').Replace('\', '/') }
        '/bin/bash' {
            $file = $args[6].Replace('/wsl/tree', $env:FAKE_TREE)
            if ($env:FAKE_IMPORT) { [IO.File]::WriteAllText($file, $env:FAKE_IMPORT) } else { $global:LASTEXITCODE = 1 }
        }
        '/usr/bin/env' {
            if ($env:FAKE_LINUX_EXIT) { $global:LASTEXITCODE = [int]$env:FAKE_LINUX_EXIT; return }
            Write-Artifact 'AlienationPC-v9.9.9-x86_64.AppImage'
            if ($env:FAKE_BAD_SUM) { [IO.File]::WriteAllText((Join-Path $env:FAKE_TREE 'dist\AlienationPC-v9.9.9-x86_64.AppImage'), 'changed') }
        }
    }
}
'@, $utf8)
    $log = Join-Path $work 'calls.log'
    $cached = Join-Path $tree 'cache\appimage-runtime\runtime-x86_64'
    function Invoke-Release([string]$Options = '', [hashtable]$Fake = @{}) {
        [IO.File]::WriteAllText($log, '')
        $values = @{ FAKE_TREE = $tree; FAKE_LOG = $log; FAKE_ARTIFACT = (Join-Path $work 'artifact.ps1'); FAKE_DISTROS = 'Ubuntu-24.04,UbuntuBuild'
            FAKE_IMPORT = 'reviewed runtime'; FAKE_WINDOWS_EXIT = ''; FAKE_LINUX_EXIT = ''; FAKE_UNUSABLE = ''; FAKE_BAD_SUM = ''; PATH = $work }
        foreach ($key in $Fake.Keys) { $values[$key] = $Fake[$key] }
        $stub = if ($Fake.ContainsKey('NoWsl')) { '' } else { ". '$(Join-Path $work 'wsl.ps1')'; " }
        $values.Remove('NoWsl')
        try {
            foreach ($key in $values.Keys) { [Environment]::SetEnvironmentVariable($key, $values[$key]) }
            $ErrorActionPreference = 'Continue'
            $output = & $hostExe -NoProfile -ExecutionPolicy Bypass -Command "$stub& '$(Join-Path $tree 'tools\package-release.ps1')' $Options; exit `$LASTEXITCODE" 2>&1 | Out-String -Width 400
            $code = $LASTEXITCODE
        } finally {
            foreach ($key in $values.Keys) { [Environment]::SetEnvironmentVariable($key, $(if ($key -eq 'PATH') { $savedPath } else { $null })) }
        }
        return @{ Code = $code; Output = $output; Calls = @([IO.File]::ReadAllLines($log)) }
    }
    function Get-LinuxCall($Run) { @($Run.Calls | Where-Object { $_ -like '*package-release-linux.sh*' }) }

    $run = Invoke-Release
    Check ($run.Code -eq 0 -and $run.Output -match 'RELEASE PREPARED') "a release is prepared in UbuntuBuild from a path with spaces and Unicode (exit $($run.Code))"
    Check ((Get-LinuxCall $run) -join "`n" -ceq '<-d><UbuntuBuild><--exec></usr/bin/env><ALN_APPIMAGE_RUNTIME=/wsl/tree/cache/appimage-runtime/runtime-x86_64></bin/bash></wsl/tree/tools/package-release-linux.sh>') 'the Linux half gets the reviewed runtime and no extra option'
    Check (@($run.Calls -like "*import-appimage-runtime.sh><$pin></wsl/tree/cache/appimage-runtime/runtime-x86_64>").Count -eq 1) 'a missing runtime is imported by the pinned SHA-256'
    $run = Invoke-Release '-Clean -SkipBuild' @{ FAKE_IMPORT = '' }
    Check ($run.Code -eq 0 -and (Get-LinuxCall $run) -like '*package-release-linux.sh><--clean><--skip-build>' -and $run.Calls[0] -eq '<package.ps1><-Clean><-SkipBuild>') '-Clean and -SkipBuild reach both platforms'
    Check (-not @($run.Calls -like '*import-appimage-runtime.sh*').Count) 'a valid cached runtime is used without an import'
    [IO.File]::WriteAllText($cached, 'reviewed runt')
    [IO.File]::WriteAllText("$cached.manifest", 'of another runtime')
    $run = Invoke-Release '' @{ FAKE_IMPORT = 'something else' }
    Check ($run.Code -eq 0 -and (Get-LinuxCall $run) -like '*<ALN_APPIMAGE_RUNTIME=>*') 'a damaged runtime and an unapproved import are never handed over'
    Check (-not (Test-Path -LiteralPath $cached) -and -not (Test-Path -LiteralPath "$cached.manifest")) 'and both leave the cache, with the manifest'

    $run = Invoke-Release '-WslDistro Focal' @{ FAKE_DISTROS = 'UbuntuBuild,Focal' }
    Check ($run.Code -eq 0 -and @($run.Calls -like '<-d><*').Count -gt 2 -and -not @($run.Calls -like '<-d><UbuntuBuild>*').Count) '-WslDistro runs everything in the distribution it names'
    foreach ($case in @(
            @{ Options = ''; Fake = @{ FAKE_DISTROS = 'Ubuntu-24.04' }; Text = 'WSL distribution UbuntuBuild does not exist'; What = 'without UbuntuBuild' },
            @{ Options = '-WslDistro Focal'; Fake = @{}; Text = 'WSL distribution Focal does not exist'; What = 'with a -WslDistro that is missing' },
            @{ Options = ''; Fake = @{ FAKE_UNUSABLE = '1' }; Text = 'WSL distribution UbuntuBuild is not usable'; What = 'with a distribution that does not start' },
            @{ Options = ''; Fake = @{ NoWsl = 1 }; Text = 'wsl.exe was not found'; What = 'without WSL' })) {
        $run = Invoke-Release $case.Options $case.Fake
        Check ($run.Code -eq 1 -and $run.Output -match $case.Text -and $run.Output -match 'RELEASE NOT PREPARED') "$($case.What) the release fails and says why"
        Check (-not @(Get-LinuxCall $run).Count -and -not @($run.Calls -like '*Ubuntu-24.04*').Count) "$($case.What) no other distribution is used"
        Check ($run.Output -match 'Windows package: OK') "$($case.What) the Windows package is still prepared"
    }
    $run = Invoke-Release '' @{ FAKE_LINUX_EXIT = '7' }
    Check ($run.Code -eq 1 -and $run.Output -match 'package-release-linux\.sh failed \(exit 7\)') 'the exit code of the Linux half is reported'
    Check (-not (Test-Path -LiteralPath (Join-Path $tree 'dist\AlienationPC-v9.9.9-x86_64.AppImage'))) 'and no AppImage of an earlier run is left as its result'
    $run = Invoke-Release '' @{ FAKE_WINDOWS_EXIT = '3' }
    Check ($run.Code -eq 1 -and $run.Output -match 'package\.ps1 failed \(exit 3\)' -and $run.Output -match 'Linux AppImage: OK') 'a failed Windows package fails the release after the Linux half ran'
    $run = Invoke-Release '' @{ FAKE_BAD_SUM = '1' }
    Check ($run.Code -eq 1 -and $run.Output -match '\.sha256 does not match the file') 'an AppImage that is not the one of its .sha256 fails the release'

    # --- the suites this integration needs, and the documents
    $list = & $hostExe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $root 'tools\test.ps1') -Filter UbuntuBuild -List | Out-String -Width 400
    foreach ($suite in 'ubuntubuild_tests.ps1', 'release_inputs_tests.ps1', 'release_contract_tests.py', 'release_config_tests.py') {
        Check ($list -match [regex]::Escape("tests\$suite")) "tools\test.ps1 -Filter UbuntuBuild selects $suite"
    }
    Check ($list -notmatch '(?m)^\s+aln-|npm test') 'and no suite that needs a build or the lobby'
    Check ((Get-Content -LiteralPath (Join-Path $root 'tools\build.sh') -Raw) -match '(?m)^\s+suite tests/ubuntubuild_tests\.sh ') 'tools/build.sh --test runs the Linux scripts'' checks'
    foreach ($document in 'docs\LINUX.md', 'docs\release.md') {
        $text = Get-Content -LiteralPath (Join-Path $root $document) -Raw
        Check ($text -match 'UbuntuBuild' -and $text -match 'manifest' -and $text -match 'SHA-256') "$document states the environment and the runtime contract"
        Check ($text -notmatch '(?i)[A-Z]:\\(Users|VisualStudio|WSL)|on this PC') "$document names no path or state of one PC"
    }

    if ($bashRun) {
        if (-not $bashRun.WaitForExit(240000)) {
            & taskkill.exe /PID $bashRun.Id /T /F 2>&1 | Out-Null
            $null = $bashRun.WaitForExit(5000)
            Check $false 'tests/ubuntubuild_tests.sh ends within 240 s'
        }
        $lines = @(Get-Content -LiteralPath (Join-Path $work 'bash.out'), (Join-Path $work 'bash.err') -Encoding UTF8)
        $summary = @($lines | Where-Object { $_ -match '^UbuntuBuild integration: (\d+) checks, (\d+) failures$' })
        if ($summary.Count -and $summary[0] -match '(\d+) checks, (\d+) failures') { $script:checks += [int]$Matches[1] }
        Check ($bashRun.ExitCode -eq 0 -and $summary.Count -eq 1) "tests/ubuntubuild_tests.sh passes (exit $($bashRun.ExitCode))"
        if ($bashRun.ExitCode -ne 0 -or -not $summary.Count) { $lines | Select-Object -Last 40 | ForEach-Object { Write-Host "  $_" } }
        else { $lines | Where-Object { $_ -match '^skipped:' } | ForEach-Object { Write-Host $_ } }
    }
} finally {
    $env:PATH = $savedPath
    if ($bashRun -and -not $bashRun.HasExited) {
        & taskkill.exe /PID $bashRun.Id /T /F 2>&1 | Out-Null
        $null = $bashRun.WaitForExit(5000)
    }
    Remove-TestTempDirectory $fixture
}

if ($script:failures) {
    Write-Host "FAILED: $script:failures of $script:checks checks" -ForegroundColor Red
    exit 1
}
Write-Host "UbuntuBuild integration: $script:checks checks passed"
exit 0
