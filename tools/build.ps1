<#
.SYNOPSIS
  Builds alienation.exe and, on Windows, trg-updater.exe incrementally (MSYS2 CLANG64, CMake + Ninja). -Run launches it.
.DESCRIPTION
  Reuses what is current and updates only what is stale: the video core dependencies (gpu\deps.txt), the pinned ANGLE
  runtime (gpu\angle-runtime.txt, cached in cache\deps), the CMake configuration and the boot image of every
  installed build (build\image\<TITLE_ID>-<version>). Every DLL the game loads ends up beside it. Development and test
  builds are RelWithDebInfo (-O2 -g -DNDEBUG); only the official packagers build Release (the same -O2 -g -DNDEBUG, in a folder of its own).
  The game is installed from the launcher (Play page, Install game...), as in a release.
  Every run writes one new log (never overwritten, kept when the build fails): build\logs\build\build_NNN.log, or with
  -Run the session log build\logs\alienation_NNN.log, which holds the [build] section and then the game's [run] lines.
.PARAMETER Run
  Launches the loader that was just built and stays attached until the game is closed. The launcher opens first
  when its rules say so (docs\LAUNCHER.md). The game continues this invocation's session log.
.PARAMETER Clean
  Deletes the selected build directory first (the installed game, the boot image and the logs are kept).
.PARAMETER Config
  RelWithDebInfo (default, the development and test build) or Release (used by the official packagers). Release builds in
  build\cmake\clang64-release, so a development binary is never packaged by accident.
.PARAMETER CheckImports
  Diagnostic: with -Run, lists the PS4 imports the runtime lacks instead of running the game.
.PARAMETER TimeoutSeconds
  Diagnostic for automated tests only: with -Run, kills the loader after this many seconds (and skips the launcher).
.PARAMETER LoaderArgs
  Extra arguments for alienation.exe (with -Run).
.EXAMPLE
  .\tools\build.ps1
  .\tools\build.ps1 -Run
#>
[CmdletBinding()]
param(
    [switch]$Run,
    [switch]$Clean,
    [switch]$CheckImports,
    [ValidateSet('RelWithDebInfo', 'Release')][string]$Config = 'RelWithDebInfo',
    [int]$TimeoutSeconds = 0,
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$LoaderArgs = @()
)

. (Join-Path $PSScriptRoot '_common.ps1')
$config = $Config
$root = $script:RepoRoot
$buildDir = Get-BuildConfigDirectory $config
$loader = Join-Path $buildDir 'bin\alienation.exe'
$markerName = '.aln_view.json'
$loadExecExit = 30 # sceSystemServiceLoadExec ended the process

# Controlled stops; a crash ends with its exception code, abort() with 3.
$stopExits = @{
    20 = 'STOP: the first unsupported PS4 import'
    21 = 'STOP: a runtime feature or limit the port does not have'
    22 = 'STOP: a guest fiber returned from its entry function'
    23 = 'STOP: a guest debug exception, unsupported unwinding or a video core assertion'
    24 = 'STOP: an Ajm decode request, which the port does not decode'
}

# The installed builds: game\prepared\<TITLE_ID>-<version> folders whose preparation finished.
function Get-PreparedBuilds {
    $prepared = Join-Path $root 'game\prepared'
    if (-not (Test-Path -LiteralPath $prepared)) { return @() }
    return @(Get-ChildItem -LiteralPath $prepared -Directory | Where-Object {
        $_.Name -match '^CUSA\d{5}-\d+\.\d+$' -and (Test-Path -LiteralPath (Join-Path $_.FullName $markerName))
    } | ForEach-Object { $_.Name })
}

function Test-Magic([string]$Path, [string]$Magic) {
    $bytes = New-Object byte[] 8
    $stream = [System.IO.File]::OpenRead($Path)
    try { $read = $stream.Read($bytes, 0, 8) } finally { $stream.Dispose() }
    return $read -eq 8 -and [System.Text.Encoding]::ASCII.GetString($bytes) -eq $Magic
}

# Rebuilt when the game was installed again, the boot image builder changed or the image has another format.
function Test-ImageCurrent([string]$View, [string]$Image) {
    $newest = (Get-Item -LiteralPath (Join-Path $View $markerName)).LastWriteTime
    foreach ($source in 'launcher\boot_image.cpp', 'launcher\game_profile.h', 'launcher\game_profile.cpp',
                        'src\aln_image_format.h') {
        $time = (Get-Item -LiteralPath (Join-Path $root $source)).LastWriteTime
        if ($time -gt $newest) { $newest = $time }
    }
    foreach ($name in 'boot.bin', 'content.bin', 'image.json') {
        $file = Join-Path $Image $name
        if (-not (Test-Path -LiteralPath $file) -or (Get-Item -LiteralPath $file).LastWriteTime -lt $newest) { return $false }
    }
    $content = Join-Path $Image 'content.bin'
    return (Test-Magic (Join-Path $Image 'boot.bin') 'ALNBOOT1') -and (Test-Magic $content 'ALNCONT1') -and
        (Get-Item -LiteralPath $content).Length -eq 28
}

$buildMode = if ($Clean) { 'complete (-Clean)' } else { 'incremental' }
$logPlan = Get-BuildLogPlan -Run:$Run
$sessionLog = Start-BuildLog $buildMode $config $logPlan.Directory $logPlan.Name -Session:$logPlan.Session
try {
$tc = Resolve-Toolchain 'auto'
$env:PATH = "$($tc.Bin);$env:PATH"
Write-Step "Toolchain clang64 ($($tc.Bin)), $config"

Sync-GpuDependencies
$angleRuntime = Sync-AngleRuntime $tc.Bin
Write-Step 'FFmpeg (gpu\ffmpeg.txt)'
$ffmpeg = (Sync-FFmpeg).Replace('\', '/')

if ($Clean -and (Test-Path -LiteralPath $buildDir)) {
    Write-Step "Cleaning $buildDir"
    Remove-Item -LiteralPath $buildDir -Recurse -Force
}
$cache = Join-Path $buildDir 'CMakeCache.txt'
$cacheExists = Test-Path -LiteralPath $cache
$configured = (Test-Path -LiteralPath (Join-Path $buildDir 'build.ninja')) -and $cacheExists -and
    (Select-String -Path $cache -SimpleMatch "CMAKE_BUILD_TYPE:STRING=$config" -Quiet)
# Another configuration or FFmpeg prefix needs a fresh cache: compiler flags and pkg-config results would otherwise stay.
$sameFFmpeg = $configured -and (Select-String -Path $cache -SimpleMatch "ALN_FFMPEG_PREFIX:PATH=$ffmpeg" -Quiet)
if (-not $configured -or -not $sameFFmpeg) {
    Write-Step 'Configuring'
    $fresh = if ($cacheExists) { @('--fresh') } else { @() }
    Invoke-Native cmake (@('-S', $root, '-B', $buildDir, '-G', 'Ninja') + $fresh + @("-DCMAKE_BUILD_TYPE=$config",
        '-DCMAKE_C_COMPILER=clang', "-DALN_FFMPEG_PREFIX=$ffmpeg"))
    if ($LASTEXITCODE -ne 0) { Stop-Tool 'CMake configuration failed' }
}
else { Write-Ok 'CMake configuration reused' }
Write-Step 'Building'
Invoke-Native ninja @('-C', $buildDir, 'alienation', 'trg-updater')
if ($LASTEXITCODE -ne 0) { Stop-Tool 'Build failed' }
if (-not (Test-Path -LiteralPath $loader)) { Stop-Tool "Missing $loader" }
Install-GameRuntime $loader $angleRuntime $tc.Bin (Join-Path $ffmpeg 'bin')

$installed = @(Get-PreparedBuilds)
if ($installed.Count -eq 0) {
    Write-Warn 'The game is not installed yet: start the game and use Install game... on the launcher''s Play page.'
}
foreach ($folder in $installed) {
    $view = Join-Path $root "game\prepared\$folder"
    $image = Join-Path $root "build\image\$folder"
    if (Test-ImageCurrent $view $image) { continue }
    Write-Step "Updating the boot image of $folder"
    # The call operator waits for a Windows-subsystem program only when its output is piped.
    $previousPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    & $loader --prepare-image $view $image 2>&1 | Out-BuildLog
    $ErrorActionPreference = $previousPreference
    if ($LASTEXITCODE -ne 0) { Stop-Tool "Boot image build failed for $folder" }
}
Write-Host ''
Write-Host "Built $loader" -ForegroundColor Green
Write-BuildLogLine "Built $loader"
}
catch {
    Stop-Tool $_.Exception.Message
}
Close-BuildLog 0
if (-not $Run) { return }

$running = @(Get-Process alienation -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $loader })
if ($running.Count -gt 0) {
    Write-Warn "alienation.exe is already running (PID $($running.Id -join ', ')); not launching another copy."
    return
}
# The loader finds the game, the boot image and user\ by itself in this tree, and continues the session log.
$buildSection = [IO.File]::ReadAllText($sessionLog)
$arguments = @()
if ($CheckImports) { $arguments += '--check-imports' }
if ($TimeoutSeconds -gt 0) { $arguments += '--aln-skip-launcher' }
$arguments += $LoaderArgs
$arguments = @(Get-SessionLoaderArgs $sessionLog $arguments)
Push-Location (Split-Path $loader -Parent)
try {
    if ($TimeoutSeconds -gt 0) {
        $process = Start-Process -FilePath $loader -ArgumentList $arguments -NoNewWindow -PassThru
        $null = $process.Handle # keeps the exit code readable after the process ends
        if (-not $process.WaitForExit($TimeoutSeconds * 1000)) {
            Write-Warn "Stopping alienation.exe after $TimeoutSeconds seconds"
            $process.Kill()
            $process.WaitForExit()
        }
        $code = $process.ExitCode
    }
    else {
        # A Windows-subsystem program is not waited for by the call operator.
        $start = @{ FilePath = $loader; NoNewWindow = $true; Wait = $true; PassThru = $true }
        if ($arguments.Count -gt 0) { $start.ArgumentList = $arguments }
        $code = (Start-Process @start).ExitCode
    }
}
finally {
    Pop-Location
}
Write-Host "alienation.exe exit code $code"
Complete-SessionLog $sessionLog $buildSection $code
Write-Host "Session log: $sessionLog"
if ($code -ne 0) {
    $logText = Get-Content -LiteralPath $sessionLog -Raw
    if ($logText -notmatch 'CRASH: the process ends with exit code') {
        $candidates = [regex]::Matches($logText, 'Diagnostics: first-chance [^\r\n]*UNCONFIRMED[^\r\n]*')
        if ($candidates.Count -gt 0) {
            Write-Warn 'The process ended without a crash report. Last first-chance fault in the log (UNCONFIRMED, not proven to be the cause):'
            Write-Host $candidates[$candidates.Count - 1].Value
        }
        else { Write-Warn 'The process ended without a crash report or a first-chance fault in the log.' }
    }
}
if ($code -eq $loadExecExit) { Write-Host 'The game requested sceSystemServiceLoadExec (see the LoadExec lines above).' }
elseif ($stopExits.ContainsKey($code)) { Write-Host "$($stopExits[$code]) (see the STOP lines in the log)" }
elseif ($code -lt 0) { Write-Host ('CRASH: exception 0x{0:X8}; the report is in the log' -f $code) }
elseif ($code -eq 3) { Write-Host 'CRASH: abort(); the report is in the log' }
exit $code
