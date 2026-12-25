# The PowerShell interpreters tools\test.ps1 runs its script suites with: at most one Windows PowerShell 5.1 and one
# PowerShell 7, known by what they report and never by their path.

function Test-WindowsSystem { return [IO.Path]::DirectorySeparatorChar -eq '\' }

# Path starts it; Executable is the program that then runs, which for a WindowsApps alias is another file.
function New-PowerShellInfo([string]$Path, [string]$Version, [string]$Edition, [string]$InstallFolder = '', [string]$Executable = '', [string]$Architecture = '') {
    if ($Version -notmatch '^(\d{1,4})\.(\d{1,4})(\.|$)') { return $null }
    $major = [int]$Matches[1]
    $short = "$major.$($Matches[2])"
    if (-not (($Edition -eq 'Desktop' -and $short -eq '5.1') -or ($Edition -eq 'Core' -and $major -ge 6))) { return $null }
    return [pscustomobject]@{
        Path = $Path; Executable = $(if ($Executable) { $Executable } else { $Path }); Home = $InstallFolder; Version = $Version; Major = $major; Edition = $Edition; Architecture = $Architecture
        Label = $(if ($Edition -eq 'Desktop') { "Windows PowerShell $short" } else { "PowerShell $Version" })
        # An update of PowerShell 7 keeps its history.
        HistoryLabel = $(if ($Edition -eq 'Desktop') { " (Windows PowerShell $short)" } else { " (PowerShell $major)" })
    }
}

# Editors can host PowerShell in a program of their own, which runs no script file.
function Get-CurrentPowerShell([string]$ProcessPath = [Diagnostics.Process]::GetCurrentProcess().MainModule.FileName) {
    $path = $ProcessPath
    if ([IO.Path]::GetFileNameWithoutExtension($path) -notin 'pwsh', 'powershell') {
        $name = if ($PSVersionTable.PSEdition -eq 'Core') { 'pwsh' } else { 'powershell' }
        $path = Join-Path $PSHOME $(if (Test-WindowsSystem) { "$name.exe" } else { $name })
    }
    return New-PowerShellInfo $path "$($PSVersionTable.PSVersion)" $PSVersionTable.PSEdition $PSHOME $path "$env:PROCESSOR_ARCHITECTURE"
}

# Asks the program itself; $null when it does not start, answer in time or make sense.
function Get-PowerShellInfo([string]$Path, [int]$TimeoutMs = 15000) {
    $info = New-Object System.Diagnostics.ProcessStartInfo($Path)
    $info.Arguments = '-NoProfile -NonInteractive -Command "[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false); $PSVersionTable.PSVersion.ToString(); ' +
        '$PSVersionTable.PSEdition; $PSHOME; [Diagnostics.Process]::GetCurrentProcess().MainModule.FileName; [string]$env:PROCESSOR_ARCHITECTURE"'
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardInput = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.StandardOutputEncoding = New-Object Text.UTF8Encoding($false)
    $process = $null
    try {
        $process = [System.Diagnostics.Process]::Start($info)
        $process.StandardInput.Close()
        $output = $process.StandardOutput.ReadToEndAsync()
        $null = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit($TimeoutMs)) { $process.Kill(); $null = $process.WaitForExit(2000); return $null }
        if ($process.ExitCode -ne 0 -or -not $output.Wait(2000)) { return $null }
        $lines = @($output.Result -split '\r?\n' | ForEach-Object { $_.Trim() })
        if ($lines.Count -lt 5) { return $null }
        return New-PowerShellInfo $Path $lines[0] $lines[1] $lines[2] $lines[3] $lines[4]
    } catch { return $null } finally { if ($process) { $process.Dispose() } }
}

function Get-PowerShellCandidates([string]$Edition, [bool]$Windows = (Test-WindowsSystem)) {
    if ($Edition -eq 'Desktop' -and -not $Windows) { return }
    $name = if ($Edition -eq 'Core') { 'pwsh' } else { 'powershell' }
    $paths = @(Get-Command $name -CommandType Application -All -ErrorAction SilentlyContinue | ForEach-Object { $_.Source })
    if ($Windows) {
        $places = if ($Edition -eq 'Core') { @($env:ProgramFiles, 'PowerShell\7\pwsh.exe'), @($env:LOCALAPPDATA, 'Microsoft\WindowsApps\pwsh.exe') } else { , @($env:SystemRoot, 'System32\WindowsPowerShell\v1.0\powershell.exe') }
        foreach ($place in $places) { if ($place[0]) { $paths += Join-Path $place[0] $place[1] } }
    }
    return @($paths | Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -Unique)
}

# Rejected names the editions that were found but could not be used.
function Select-PowerShells($Current, [object[]]$Others = @(), [string[]]$Rejected = @(), [bool]$Windows = (Test-WindowsSystem)) {
    $known = @(@($Current) + $Others | Where-Object { $_ })
    $desktop = $known | Where-Object { $_.Edition -eq 'Desktop' } | Select-Object -First 1
    $core = $known | Where-Object { $_.Edition -eq 'Core' -and $_.Major -ge 7 } | Select-Object -First 1
    return [pscustomobject]@{
        Current = $Current; Desktop = $desktop; Core = $core; All = @(@($desktop, $core) | Where-Object { $_ })
        Missing = @(if ($Windows -and -not $desktop) { 'Windows PowerShell 5.1' }; if (-not $core) { 'PowerShell 7' }); Rejected = @($Rejected)
    }
}

function Find-PowerShells($Current = (Get-CurrentPowerShell), [scriptblock]$Candidates = { param($Edition) Get-PowerShellCandidates $Edition }, [scriptblock]$Probe = { param($Path) Get-PowerShellInfo $Path }) {
    $found = @()
    $rejected = @()
    foreach ($edition in 'Desktop', 'Core') {
        if ((Select-PowerShells $Current).$edition) { continue }
        $paths = @(& $Candidates $edition | Where-Object { $_ })
        $usable = $null
        foreach ($path in $paths) {
            $usable = (Select-PowerShells (& $Probe $path)).$edition
            if ($usable) { $found += $usable; break }
        }
        if ($paths.Count -and -not $usable) { $rejected += $(if ($edition -eq 'Desktop') { 'Windows PowerShell 5.1' } else { 'PowerShell 7' }) }
    }
    return Select-PowerShells $Current $found $rejected
}
