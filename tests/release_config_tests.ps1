$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\tools\_common.ps1')

$checks = 0
$failures = 0
function Check([bool]$Condition, [string]$Message) {
    $script:checks++
    if (-not $Condition) {
        $script:failures++
        Write-Host "FAIL: $Message" -ForegroundColor Red
    }
}

function New-FakeBuild([string]$Directory, [string]$Configuration, [string]$Flags, [bool]$Run) {
    New-Item -ItemType Directory -Force (Join-Path $Directory 'bin') | Out-Null
    [IO.File]::WriteAllText((Join-Path $Directory 'src.c'), "int main(void) { return 0; }`n")
    [IO.File]::WriteAllText((Join-Path $Directory 'CMakeCache.txt'),
        "CMAKE_BUILD_TYPE:STRING=$Configuration`nCMAKE_C_FLAGS_RELEASE:STRING=$Flags`nCMAKE_CXX_FLAGS_RELEASE:STRING=$Flags`n")
    $linkFlags = "$Flags --no-insert-timestamp"
    [IO.File]::WriteAllText((Join-Path $Directory 'build.ninja'),
        "rule cc`n  command = cmd /c echo -c $Flags > `$out`n" +
        "rule link`n  command = cmd /c echo $linkFlags > `$out`n" +
        "build obj.o: cc src.c`nbuild bin\alienation: link obj.o`nbuild alienation: phony bin\alienation`n")
    if ($Run) {
        & ninja -C $Directory alienation | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "could not prepare the fake build in $Directory" }
    }
}

function New-FakePe([string]$Path, [UInt16]$DllCharacteristics, [UInt32[]]$SectionFlags, [UInt16]$Subsystem = 2, [string]$Manifest = '') {
    $pe = 0x80
    $optional = $pe + 24
    $optionalSize = 240
    $bytes = New-Object byte[] ($optional + $optionalSize + 40 * $SectionFlags.Count)
    [BitConverter]::GetBytes([int32]$pe).CopyTo($bytes, 0x3c)
    [BitConverter]::GetBytes([UInt32]0x4550).CopyTo($bytes, $pe)
    [BitConverter]::GetBytes([UInt16]$SectionFlags.Count).CopyTo($bytes, $pe + 6)
    [BitConverter]::GetBytes([UInt16]$optionalSize).CopyTo($bytes, $pe + 20)
    [BitConverter]::GetBytes([UInt16]0x20B).CopyTo($bytes, $optional)
    [BitConverter]::GetBytes($Subsystem).CopyTo($bytes, $optional + 68)
    [BitConverter]::GetBytes($DllCharacteristics).CopyTo($bytes, $optional + 70)
    for ($i = 0; $i -lt $SectionFlags.Count; $i++) {
        $at = $optional + $optionalSize + 40 * $i
        [Text.Encoding]::ASCII.GetBytes(".s$i").CopyTo($bytes, $at)
        [BitConverter]::GetBytes($SectionFlags[$i]).CopyTo($bytes, $at + 36)
    }
    [IO.File]::WriteAllBytes($Path, $bytes + [Text.Encoding]::ASCII.GetBytes($Manifest))
}

# A PE32+ image whose sections each hold 0x200 raw bytes from 0x400 on; optional debug directory, COFF symbol table
# pointer, bytes after the last section and a certificate table at the end of the file.
function New-FakeImage([string]$Path, [string[]]$Sections, [UInt32]$DebugSize = 0, [UInt32]$SymbolTable = 0,
                       [int]$Trailing = 0, [int]$Certificate = 0) {
    $pe = 0x80
    $optional = $pe + 24
    $optionalSize = 240
    $length = 0x400 + 0x200 * $Sections.Count + $Trailing
    $bytes = New-Object byte[] ($length + $Certificate)
    [BitConverter]::GetBytes([int32]$pe).CopyTo($bytes, 0x3c)
    [BitConverter]::GetBytes([UInt32]0x4550).CopyTo($bytes, $pe)
    [BitConverter]::GetBytes([UInt16]$Sections.Count).CopyTo($bytes, $pe + 6)
    [BitConverter]::GetBytes($SymbolTable).CopyTo($bytes, $pe + 12)
    [BitConverter]::GetBytes([UInt16]$optionalSize).CopyTo($bytes, $pe + 20)
    [BitConverter]::GetBytes([UInt16]0x20B).CopyTo($bytes, $optional)
    [BitConverter]::GetBytes([UInt32]16).CopyTo($bytes, $optional + 108)
    if ($Certificate) {
        [BitConverter]::GetBytes([UInt32]$length).CopyTo($bytes, $optional + 144)
        [BitConverter]::GetBytes([UInt32]$Certificate).CopyTo($bytes, $optional + 148)
    }
    [BitConverter]::GetBytes($DebugSize).CopyTo($bytes, $optional + 164)
    for ($i = 0; $i -lt $Sections.Count; $i++) {
        $at = $optional + $optionalSize + 40 * $i
        [Text.Encoding]::ASCII.GetBytes($Sections[$i]).CopyTo($bytes, $at)
        [BitConverter]::GetBytes([UInt32]0x200).CopyTo($bytes, $at + 16)
        [BitConverter]::GetBytes([UInt32](0x400 + 0x200 * $i)).CopyTo($bytes, $at + 20)
    }
    [IO.File]::WriteAllBytes($Path, $bytes)
}

function Test-PeDebugMetadata([string]$Directory) {
    $path = Join-Path $Directory 'metadata.exe'
    $plain = @('.text', '.rdata', '.buildid', '.data', '.pdata', '.tls', '.rsrc', '.reloc')
    # The released layout: lld's build id (.buildid and the CodeView debug directory) and nothing else.
    New-FakeImage $path $plain -DebugSize 28
    $clean = @(Get-PeDebugMetadataProblems $path)
    Check ($clean.Count -eq 0) ("the debug metadata check refused a program with only its build id: " + ($clean -join '; '))
    New-FakeImage $path ($plain | Where-Object { $_ -ne '.buildid' })
    Check (@(Get-PeDebugMetadataProblems $path).Count -eq 0) 'the debug metadata check refused a program without a build id'
    # The 0.2.1 and first 0.2.2 layout: --add-gnu-debuglink adds section /4, whose name lives in a COFF string table
    # written after the last section.
    New-FakeImage $path ($plain + '/4') -DebugSize 28 -SymbolTable 0x1400 -Trailing 0x200
    $linked = @(Get-PeDebugMetadataProblems $path)
    Check ((Get-Matching $linked 'debug section /4') -eq 1) 'the debug metadata check missed a debug link section'
    Check ((Get-Matching $linked 'COFF symbol or string table') -eq 1) 'the debug metadata check missed a COFF string table'
    Check ((Get-Matching $linked '512 bytes after its last section') -eq 1) 'the debug metadata check missed the string table after the sections'
    New-FakeImage $path ($plain + '.debug_i')
    Check ((Get-Matching (Get-PeDebugMetadataProblems $path) 'debug section \.debug_i') -eq 1) 'the debug metadata check missed DWARF'
    New-FakeImage $path $plain -Trailing 16
    Check ((Get-Matching (Get-PeDebugMetadataProblems $path) '16 bytes after its last section') -eq 1) 'the debug metadata check missed appended data'
    New-FakeImage $path $plain -Certificate 0x100
    Check (@(Get-PeDebugMetadataProblems $path).Count -eq 0) 'the debug metadata check refused an Authenticode signature'
    New-FakeImage $path $plain -Trailing 16 -Certificate 0x100
    Check ((Get-Matching (Get-PeDebugMetadataProblems $path) 'bytes after its last section') -eq 1) 'the debug metadata check accepted data before a signature'
    [IO.File]::WriteAllText($path, 'not a program')
    Check ((Get-Matching (Get-PeDebugMetadataProblems $path) 'not a PE file') -eq 1) 'the debug metadata check accepted a file that is not a program'
}

function Get-Matching([string[]]$Problems, [string]$Pattern) {
    return @(@($Problems) | Where-Object { $_ -match $Pattern }).Count
}

function Test-PeProtections([string]$Directory) {
    $code = [UInt32]0x60000020L
    $data = [UInt32]0xC0000040L
    $path = Join-Path $Directory 'fake.exe'
    New-FakePe $path 0x8140 @($code, $data)
    Check (@(Get-PeProtectionProblems $path).Count -eq 0) 'the PE check refused ASLR, DEP and separate code and data'
    Check ((Get-Matching (Get-PeProtectionProblems $path -RequireHighEntropy) 'high-entropy') -eq 1) 'the PE check missed high-entropy ASLR off'
    New-FakePe $path 0x8160 @($code, $data)
    Check (@(Get-PeProtectionProblems $path -RequireHighEntropy).Count -eq 0) 'the PE check refused high-entropy ASLR'
    New-FakePe $path 0x8100 @($code, $data)
    Check ((Get-Matching (Get-PeProtectionProblems $path) 'DYNAMIC_BASE') -eq 1) 'the PE check missed ASLR off'
    New-FakePe $path 0x8040 @($code, $data)
    Check ((Get-Matching (Get-PeProtectionProblems $path) 'NX_COMPAT') -eq 1) 'the PE check missed DEP off'
    New-FakePe $path 0x8140 @($code, [UInt32]0xE0000020L)
    Check ((Get-Matching (Get-PeProtectionProblems $path) '\.s1 is writable and executable') -eq 1) 'the PE check missed a writable executable section'
    New-FakePe $path 0x8140 @($code, $data) 3
    Check ((Get-Matching (Get-PeProtectionProblems $path) 'not a Windows GUI program') -eq 1) 'the PE check missed a console program'
    New-FakePe $path 0x8140 @($code, $data) 2 '<requestedExecutionLevel level="asInvoker" uiAccess="false"/>'
    Check (@(Get-PeProtectionProblems $path -RequireAsInvoker).Count -eq 0) 'the PE check refused a program declaring asInvoker'
    New-FakePe $path 0x8140 @($code, $data) 2 '<requestedExecutionLevel level="requireAdministrator" uiAccess="false"/>'
    Check ((Get-Matching (Get-PeProtectionProblems $path -RequireAsInvoker) 'asInvoker') -eq 1) 'the PE check missed another execution level'
    New-FakePe $path 0x8140 @($code, $data)
    Check ((Get-Matching (Get-PeProtectionProblems $path -RequireAsInvoker) 'asInvoker') -eq 1) 'the PE check missed a missing execution level'
    [IO.File]::WriteAllText($path, 'not a program')
    Check ((Get-Matching (Get-PeProtectionProblems $path) 'not a PE file') -eq 1) 'the PE check accepted a file that is not a program'
}

$temp = [IO.Path]::GetFullPath((Join-Path ([IO.Path]::GetTempPath()) ('aln-release-config-' + [guid]::NewGuid().ToString('N'))))
$repo = [IO.Path]::GetFullPath($script:RepoRoot)
if ($temp -eq $repo -or $temp.StartsWith($repo + [IO.Path]::DirectorySeparatorChar)) { throw "unsafe fixture path: $temp" }
New-Item -ItemType Directory -Force $temp | Out-Null
try {
    Check ((Get-BuildConfigDirectory 'Release') -ne (Get-BuildConfigDirectory 'RelWithDebInfo')) 'Release and development builds share a directory'
    $releaseFlags = '-O2 -g -DNDEBUG -fdebug-prefix-map=/src=/aln/src -fstack-protector-strong'
    New-FakeBuild (Join-Path $temp 'release') 'Release' $releaseFlags $true
    $release = @(Get-ReleaseBuildProblems (Join-Path $temp 'release') 'alienation')
    Check ($release.Count -eq 0) ("the Release gate refused a Release build: " + ($release -join '; '))

    $variants = [ordered]@{
        unprotected = @('-O2 -g -DNDEBUG -fdebug-prefix-map=/src=/aln/src', 'stack-protector', 'a Windows build without stack protection')
        o3          = @('-O3 -g -DNDEBUG -fdebug-prefix-map=/src=/aln/src -fstack-protector-strong', 'optimization level', '-O3')
        o1          = @('-O1 -O2 -g -DNDEBUG -fdebug-prefix-map=/src=/aln/src -fstack-protector-strong', 'optimization level', 'a second optimization level')
        nodebug     = @('-O2 -DNDEBUG -fdebug-prefix-map=/src=/aln/src -fstack-protector-strong', 'has no -g|has -g', 'a build without -g')
        nodefine    = @('-O2 -g -fdebug-prefix-map=/src=/aln/src -fstack-protector-strong', 'NDEBUG', 'a build without NDEBUG')
        unmapped    = @('-O2 -g -DNDEBUG -fstack-protector-strong', 'debug-prefix-map', 'a build with host paths in its debug information')
    }
    foreach ($name in $variants.Keys) {
        New-FakeBuild (Join-Path $temp $name) 'Release' $variants[$name][0] $true
        $found = @(Get-ReleaseBuildProblems (Join-Path $temp $name) 'alienation')
        Check (($found -join ' ') -match $variants[$name][1]) "the Release gate accepted $($variants[$name][2])"
    }

    New-FakeBuild (Join-Path $temp 'dev') 'RelWithDebInfo' '-O2 -g -DNDEBUG' $false
    $dev = @(Get-ReleaseBuildProblems (Join-Path $temp 'dev') 'alienation')
    Check ($dev.Count -gt 0) 'the Release gate accepted RelWithDebInfo'
    Check (($dev -join ' ') -match 'Release|RelWithDebInfo') 'the Release gate did not name the wrong configuration'

    Test-PeProtections $temp
    Test-PeDebugMetadata $temp

    New-FakeBuild (Join-Path $temp 'stale') 'Release' $releaseFlags $true
    (Get-Item -LiteralPath (Join-Path $temp 'stale\src.c')).LastWriteTime = (Get-Date).AddMinutes(1)
    $stale = @(Get-ReleaseBuildProblems (Join-Path $temp 'stale') 'alienation')
    Check ($stale.Count -gt 0) 'the Release gate accepted pending work'

    $updaterDir = Join-Path $temp 'updater-o3'
    New-Item -ItemType Directory -Force (Join-Path $updaterDir 'bin') | Out-Null
    [IO.File]::WriteAllText((Join-Path $updaterDir 'src.c'), "int main(void) { return 0; }`n")
    [IO.File]::WriteAllText((Join-Path $updaterDir 'updater.c'), "int main(void) { return 0; }`n")
    [IO.File]::WriteAllText((Join-Path $updaterDir 'CMakeCache.txt'),
        "CMAKE_BUILD_TYPE:STRING=Release`nCMAKE_C_FLAGS_RELEASE:STRING=$releaseFlags`nCMAKE_CXX_FLAGS_RELEASE:STRING=$releaseFlags`n")
    [IO.File]::WriteAllText((Join-Path $updaterDir 'build.ninja'),
        "rule cc`n  command = cmd /c echo -c $releaseFlags > `$out`n" +
        "rule cc_bad`n  command = cmd /c echo -c -O3 -g -DNDEBUG -fdebug-prefix-map=/src=/aln/src -fstack-protector-strong > `$out`n" +
        "rule link`n  command = cmd /c echo $releaseFlags --no-insert-timestamp > `$out`n" +
        "build obj.o: cc src.c`nbuild bin\alienation: link obj.o`nbuild alienation: phony bin\alienation`n" +
        "build upd.o: cc_bad updater.c`nbuild bin\trg-updater: link upd.o`nbuild trg-updater: phony bin\trg-updater`n")
    & ninja -C $updaterDir alienation trg-updater | Out-Null
    $updaterFound = @(Get-ReleaseBuildProblems $updaterDir 'alienation')
    Check (($updaterFound -join ' ') -match 'optimization level') 'the Release gate accepted trg-updater compiled with -O3'
} finally {
    if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp -Recurse -Force }
}
Write-Host "$checks checks, $failures failures"
if ($failures) { exit 1 }
