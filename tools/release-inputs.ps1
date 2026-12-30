# What a release needs that is not in Git: the reviewed AppImage runtime, kept in cache\ (ignored, never mirrored or
# packaged), and the WSL distribution that builds the AppImage. Dot-sourced by tools\package-release.ps1 and its tests.

function Get-PinnedRuntimeSha256([string]$Root) {
    $baseline = Get-Content -LiteralPath (Join-Path $Root 'patches\appimage-runtime\baseline.env') -Raw
    if ($baseline -notmatch '(?m)^RUNTIME_SHA256=([0-9a-f]{64})\s*$') { throw 'RUNTIME_SHA256 not found in patches\appimage-runtime\baseline.env' }
    return $Matches[1]
}

function Test-PinnedRuntime([string]$File, [string]$Sha256) {
    (Test-Path -LiteralPath $File -PathType Leaf) -and (Get-FileHash -LiteralPath $File -Algorithm SHA256).Hash.ToLowerInvariant() -eq $Sha256
}

# cache\appimage-runtime\runtime-x86_64 when it has the pinned SHA-256. Otherwise $Import is asked to place a copy there
# (from the UbuntuBuild runtime store or a WSL packaging cache); a file with any other hash is deleted and $null returned,
# so nothing unreviewed is used.
function Resolve-ReviewedRuntime([string]$Root, [scriptblock]$Import) {
    $sha256 = Get-PinnedRuntimeSha256 $Root
    $file = Join-Path $Root 'cache\appimage-runtime\runtime-x86_64'
    if (Test-PinnedRuntime $file $sha256) { return $file }
    Remove-Item -LiteralPath $file, "$file.manifest" -ErrorAction SilentlyContinue
    if ($Import) {
        New-Item -ItemType Directory -Force (Split-Path $file -Parent) | Out-Null
        & $Import $file $sha256
        if (Test-PinnedRuntime $file $sha256) { return $file }
        Remove-Item -LiteralPath $file, "$file.manifest" -ErrorAction SilentlyContinue
    }
    return $null
}

function Get-WslDistroNames {
    $ErrorActionPreference = 'Continue'
    @(& wsl.exe --list --quiet 2>$null | ForEach-Object { ("$_" -replace "`0", '').Trim() } | Where-Object { $_ })
}

function Get-WslSetupHint([string]$Distro) {
    if ($Distro -eq 'UbuntuBuild') { return 'UbuntuBuild is provisioned once for all projects (ubuntu-build/docs/MIGRATION.md; check it with ub-doctor).' }
    return "An Ubuntu 20.04 distribution of its own is prepared by packaging/linux/ci-deps.sh (docs/LINUX.md); without -WslDistro, UbuntuBuild is used."
}

# Why $Distro cannot build the AppImage, or $null. No other distribution is tried, and none is created or changed.
function Get-WslDistroProblem([string]$Distro) {
    if ((Get-WslDistroNames) -notcontains $Distro) { return "WSL distribution $Distro does not exist. $(Get-WslSetupHint $Distro)" }
    $ErrorActionPreference = 'Continue'
    $probe = (& wsl.exe -d $Distro --exec /bin/uname -sm 2>&1 | Out-String) -replace "`0", ''
    if ($LASTEXITCODE -ne 0 -or $probe -notmatch 'Linux x86_64') { return "WSL distribution $Distro is not usable ($($probe.Trim())). $(Get-WslSetupHint $Distro)" }
    return $null
}

# $Path in $Distro, or '' when it cannot be converted. wslpath answers in UTF-8 whatever the console's code page is.
function ConvertTo-WslPath([string]$Distro, [string]$Path) {
    $encoding = [Console]::OutputEncoding
    try { [Console]::OutputEncoding = New-Object Text.UTF8Encoding($false) } catch { $null = $_ }
    try {
        $converted = (& wsl.exe -d $Distro --exec /usr/bin/wslpath -a -u $Path | Out-String).Trim()
        if ($LASTEXITCODE -ne 0) { return '' }
        return $converted
    } finally {
        try { [Console]::OutputEncoding = $encoding } catch { $null = $_ }
    }
}
