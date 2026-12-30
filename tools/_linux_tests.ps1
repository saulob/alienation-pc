# The Linux half of tools\test.ps1 -Issue and of -Filter with a bug report: the same test targets built and run as native
# programs in the WSL distribution UbuntuBuild by tools\test-linux-targets.sh. Part of test.ps1: uses its Invoke-Process,
# New-Result, $root and $runOwner, and release-inputs.ps1. No other distribution is tried, and none is changed, stopped or
# created.

$script:LinuxDistro = 'UbuntuBuild'
$script:LinuxScript = ''
$script:LinuxProblem = ''
$script:LinuxRunning = $false
$script:LinuxStates = @{}
$script:LinuxNotBuilt = $false
$script:LinuxNodeProblem = ''
$script:LinuxPythonProblem = ''

function Get-LinuxProblem {
    if (-not (Get-Command wsl.exe -ErrorAction SilentlyContinue)) { return 'WSL is not installed: wsl.exe was not found' }
    $problem = Get-WslDistroProblem $script:LinuxDistro
    if ($problem) { return $problem }
    $script:LinuxScript = ConvertTo-WslPath $script:LinuxDistro (Join-Path $root 'tools\test-linux-targets.sh')
    if (-not $script:LinuxScript) { return "WSL distribution $script:LinuxDistro cannot reach the folder of this repository" }
    return ''
}

# Looks once in a run; without Linux its suites are one problem.
function Test-Linux {
    if (-not $script:LinuxScript -and -not $script:LinuxProblem) {
        $script:LinuxProblem = Get-LinuxProblem
        if ($script:LinuxProblem) { Add-ValidationProblem 'Linux' $script:LinuxProblem -InSuites }
    }
    return -not $script:LinuxProblem
}

function Invoke-Linux([string[]]$Command, [int]$TimeoutSec) {
    $script:LinuxRunning = $true
    try {
        $words = @('-d', $script:LinuxDistro, '--exec', '/usr/bin/env', "ALN_RUN_OWNER=$runOwner", '/bin/bash', $script:LinuxScript) + $Command
        return Invoke-Process 'wsl.exe' $words $root $TimeoutSec -Live -NoInput -CodePage 65001
    } finally { $script:LinuxRunning = $false }
}

# Linux programs outlive the wsl.exe that started them. Only what carries this run's mark is ended.
function Stop-LinuxOwned {
    if (-not $script:LinuxRunning) { return }
    $stop = 'for s in TERM TERM KILL KILL; do found=$(grep -lsz -e ^ALN_RUN_OWNER=$1 /proc/[0-9]*/environ); [[ -z $found ]] && exit 0; ' +
        'for f in $found; do f=${f#/proc/}; kill -$s ${f%/environ} 2>/dev/null; done; sleep 2; done; exit 0'
    & wsl.exe -d $script:LinuxDistro --exec /bin/bash -c $stop 'aln-stop' $runOwner 2>&1 | Out-Null
}

# The Node.js of the suites with a lobby or a Worker test, before anything is built: without it they cannot run at all.
function Update-LinuxNode {
    Set-RunStage 'Preparing' "Node.js of $script:LinuxDistro"
    if (-not (Test-Linux)) { return }
    $run = Invoke-Linux (@('nodejs') + @(if ($Build) { '--fetch' })) 900
    if ($run.Code -eq 0 -and $run.Lines -ccontains '@@aln-linux nodejs current') { return }
    $said = @($run.Lines | Where-Object { $_ -cmatch '^(ERROR|TIMEOUT): ' })
    $script:LinuxNodeProblem = if ($said.Count) { $said[-1] -creplace '^ERROR: ' } else { "Node.js in $script:LinuxDistro could not be checked (exit code $($run.Code))" }
    $how = "wsl.exe -d $script:LinuxDistro --exec /bin/bash $script:LinuxScript nodejs --fetch"
    Add-ValidationProblem "Node.js in $script:LinuxDistro" "$script:LinuxNodeProblem; one run with -Build prepares it`nThat uses the network and changes only the cache of this project. Without building anything:`n$how" -InSuites
}

# The Python environment of the Linux suites, before anything is built; test.ps1 installs nothing in it.
function Update-LinuxPython {
    Set-RunStage 'Preparing' "Python of $script:LinuxDistro"
    if (-not (Test-Linux)) { return }
    $run = Invoke-Linux @('ready', 'python') 900
    if ($run.Code -eq 0 -and $run.Lines -ccontains '@@aln-linux python current') { return }
    $said = @($run.Lines | Where-Object { $_ -cmatch '^(ERROR|TIMEOUT): ' })
    $script:LinuxPythonProblem = if ($said.Count) { $said[-1] -creplace '^ERROR: ' } else { "Python in $script:LinuxDistro could not be checked (exit code $($run.Code))" }
    $checkout = $script:LinuxScript -creplace '/tools/[^/]+$'
    $how = "wsl.exe -d $script:LinuxDistro --exec /bin/bash $checkout/packaging/linux/test-deps.sh --wrangler $checkout"
    Add-ValidationProblem "Python in $script:LinuxDistro" "$script:LinuxPythonProblem`nOne command prepares it (network; changes only the cache of this project):`n$how" -InSuites
}

# A test file of the repository run in Linux: nothing to build.
function Invoke-LinuxFileSuite([string]$Mode, [string]$File, [string[]]$Arguments, [int]$TimeoutSec) {
    if (-not (Test-Linux)) { return New-Result 127 @($script:LinuxProblem) 'Linux unavailable' }
    if ($Mode -eq 'python' -and $script:LinuxPythonProblem) { return New-Result 127 @($script:LinuxPythonProblem) 'Linux unavailable' }
    if ($Mode -eq 'workerd') {
        if ($script:LinuxNodeProblem) { return New-Result 127 @($script:LinuxNodeProblem) 'Linux unavailable' }
        $ready = Invoke-Linux @('ready', 'workerd') 300
        if ($ready.Lines -cnotcontains '@@aln-linux workerd current') { return New-Result 127 @("Wrangler is not prepared in $script:LinuxDistro (packaging/linux/test-deps.sh --wrangler)") 'Linux unavailable' }
    }
    return Invoke-LinuxProgram (@($Mode, "$TimeoutSec", ($File -replace '\\', '/')) + $Arguments) $TimeoutSec
}

# Builds the targets, or with -NoBuild only looks at them, and keeps what test-linux-targets.sh says of each.
function Update-LinuxBinaries([string[]]$Targets) {
    if (-not $Targets.Count) { return }
    Set-RunStage 'Preparing' "Linux ($script:LinuxDistro)"
    if (-not (Test-Linux)) { return }
    if ($NoBuild) { $run = Invoke-Linux (@('check') + $Targets) 900 }
    else {
        $options = @(if ($Jobs -gt 0) { '--jobs'; "$Jobs" }; if ($Build) { '--fetch' })
        Write-Validation ('Building {0} Linux test target(s) incrementally: {1}' -f $Targets.Count, ($Targets -join ', '))
        $run = Invoke-NinjaBuild $Targets.Count { Invoke-Linux (@('build') + $options + $Targets) 3600 }
    }
    foreach ($line in $run.Lines) { if ($line -match '^@@aln-linux (\S+) (current|stale|missing|unplanned)\s*$') { $script:LinuxStates[$Matches[1]] = $Matches[2] } }
    $left = @($Targets | Where-Object { $script:LinuxStates[$_] -ne 'current' })
    if ($run.Code -eq 0 -and ($NoBuild -or -not $left.Count)) { return }
    $script:LinuxNotBuilt = -not $NoBuild
    $what = if ($NoBuild) { 'check of the Linux test targets' } else { 'build of the Linux test targets' }
    Add-ValidationProblem $what $(if ($run.TimedOut) { $run.Lines[-1] } elseif ($run.Code) { "exit code $($run.Code)" } else { "not current after the build: $($left -join ', ')" }) $run.Lines -InSuites:($left.Count -gt 0)
}

function Get-LinuxBinaryProblem([string]$Name) {
    $state = $script:LinuxStates[$Name]
    if ($state -eq 'current') { return $null }
    if (-not $NoBuild) { return 'the Linux test target did not build, so its old binary was not run' }
    $how = 'run without -NoBuild'
    if ($state -eq 'missing') { return "no Linux test binary build/cmake/linux/bin/$Name ($how)" }
    if ($state -eq 'stale') { return "the Linux binary is older than its sources ($how)" }
    return "the Linux build folder is out of date or could not be planned, so the binary cannot be trusted ($how)"
}

function Invoke-LinuxSuite([string]$Name, [string[]]$Arguments, [int]$TimeoutSec, [bool]$Lobby) {
    if (-not (Test-Linux)) { return New-Result 127 @($script:LinuxProblem) 'Linux unavailable' }
    if ($Lobby -and $script:LinuxNodeProblem) { return New-Result 127 @($script:LinuxNodeProblem) 'Linux unavailable' }
    $problem = Get-LinuxBinaryProblem $Name
    if ($problem) { return New-Result 127 @($problem) 'test binary' }
    $mode = if ($Lobby) { 'lobby' } else { 'run' }
    return Invoke-LinuxProgram (@($mode, "$TimeoutSec", $Name) + $Arguments) $TimeoutSec
}

# The program is stopped inside Linux first; the rest covers the start of the distribution and a wait for a build slot.
function Invoke-LinuxProgram([string[]]$Command, [int]$TimeoutSec) {
    $run = Invoke-Linux $Command ($TimeoutSec + 300)
    if ($run.Code -eq 124) { $run.TimedOut = $true }
    return $run
}

# One test file of the lobby Worker or its test folder: nothing to build, only Node.js.
function Invoke-LinuxNodeSuite([string]$File, [int]$TimeoutSec) {
    if (-not (Test-Linux)) { return New-Result 127 @($script:LinuxProblem) 'Linux unavailable' }
    if ($script:LinuxNodeProblem) { return New-Result 127 @($script:LinuxNodeProblem) 'Linux unavailable' }
    return Invoke-LinuxProgram @('node', "$TimeoutSec", $File) $TimeoutSec
}
