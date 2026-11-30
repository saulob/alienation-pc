function Get-CanonicalTestDirectory([string]$Path) {
    if ([string]::IsNullOrWhiteSpace($Path) -or -not [IO.Path]::IsPathRooted($Path) -or
        $Path -match '(^|[\\/])(\.{1,2}|\.git|\.claude)([\\/]|$)') {
        throw "Unsafe test directory: '$Path'"
    }
    $absolute = [IO.Path]::GetFullPath($Path)
    if ($absolute.TrimEnd('\', '/') -ne $Path.Replace([IO.Path]::AltDirectorySeparatorChar,
            [IO.Path]::DirectorySeparatorChar).TrimEnd('\', '/')) {
        throw "Noncanonical test directory: $Path"
    }
    $anchor = [IO.Path]::GetPathRoot($absolute)
    $item = Get-Item -Force -LiteralPath $anchor -ErrorAction Stop
    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Reparse point in test directory: $anchor" }
    foreach ($part in ($absolute.Substring($anchor.Length).TrimEnd('\', '/') -split '[\\/]')) {
        if (!$part) { continue }
        if ($part -match '[*?]|[. ]$') { throw "Unsafe test path segment: $part" }
        $children = @($item.GetDirectories($part))
        if ($children.Count -ne 1) { throw "Cannot resolve test directory: $Path" }
        $item = $children[0]
        if ($item.Name -in '.git', '.claude' -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Unsafe test directory entry: $($item.FullName)"
        }
    }
    return $item
}

function New-TestTempDirectory([string]$Prefix, [string]$Checkout) {
    $parent = Get-CanonicalTestDirectory ([IO.Path]::GetTempPath())
    $root = (Get-CanonicalTestDirectory $Checkout).FullName.TrimEnd('\', '/')
    $parentPath = $parent.FullName.TrimEnd('\', '/')
    if ($parentPath -eq $root -or $parentPath.StartsWith($root + [IO.Path]::DirectorySeparatorChar,
            [StringComparison]::OrdinalIgnoreCase) -or $Prefix -notmatch '^[a-z0-9-]+$') {
        throw "Unsafe test temporary parent: $parentPath"
    }
    $path = Join-Path $parent.FullName ($Prefix + '-' + [guid]::NewGuid().ToString('N'))
    $item = New-Item -ItemType Directory -Path $path -ErrorAction Stop
    return [pscustomobject]@{ Path = $item.FullName; Parent = $parentPath; Checkout = $root }
}

function Remove-TestTempDirectory($Fixture) {
    $directory = Get-CanonicalTestDirectory $Fixture.Path
    $root = $Fixture.Checkout + [IO.Path]::DirectorySeparatorChar
    $path = $directory.FullName + [IO.Path]::DirectorySeparatorChar
    if (!$directory.Parent -or $directory.Parent.FullName.TrimEnd('\', '/') -ne $Fixture.Parent -or
        $path.StartsWith($root, [StringComparison]::OrdinalIgnoreCase) -or
        $root.StartsWith($path, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Unsafe test cleanup path: $path"
    }
    $pending = [Collections.Generic.Stack[string]]::new()
    $pending.Push($directory.FullName)
    while ($pending.Count) {
        foreach ($child in Get-ChildItem -LiteralPath ($pending.Pop()) -Force -ErrorAction Stop) {
            if (($child.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
                $child.Name -in '.git', '.claude') {
                throw "Unsafe test cleanup entry: $($child.FullName)"
            }
            if ($child.PSIsContainer) { $pending.Push($child.FullName) }
        }
    }
    Remove-Item -LiteralPath $directory.FullName -Recurse -Force -ErrorAction Stop
}
