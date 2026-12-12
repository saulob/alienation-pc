# Reads a Git path list with -z so names with spaces, Unicode or newlines are returned exactly as stored.
function ConvertFrom-GitPathList([string]$Text) {
    if (-not $Text) { return @() }
    return @($Text.Split([char]0) | Where-Object { $_.Length -gt 0 })
}

function Get-GitPaths([string]$Repository, [string[]]$Arguments = @(), [int]$TimeoutSec = 120) {
    if (-not (Get-Command git -CommandType Application -ErrorAction SilentlyContinue)) {
        return [pscustomobject]@{ Code = 127; Paths = @(); Error = 'git was not found' }
    }
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = 'git'
    $info.Arguments = (@($Arguments) + @('-z')) -join ' '
    $info.WorkingDirectory = $Repository
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.StandardOutputEncoding = New-Object System.Text.UTF8Encoding($false)
    $info.StandardErrorEncoding = New-Object System.Text.UTF8Encoding($false)
    $process = [System.Diagnostics.Process]::Start($info)
    $stdout = $process.StandardOutput.ReadToEndAsync()
    $stderr = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit($TimeoutSec * 1000)) {
        try { $process.Kill() } catch { $null = $_ }
        $process.WaitForExit(5000) | Out-Null
        $process.Dispose()
        return [pscustomobject]@{ Code = 124; Paths = @(); Error = "git did not finish within $TimeoutSec s" }
    }
    $process.WaitForExit()
    $code = $process.ExitCode
    $text = $stdout.Result
    $errorText = $stderr.Result
    $process.Dispose()
    return [pscustomobject]@{ Code = $code; Paths = @(ConvertFrom-GitPathList $text); Error = $errorText.Trim() }
}
