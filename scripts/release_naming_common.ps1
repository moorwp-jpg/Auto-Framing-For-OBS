$ErrorActionPreference = "Stop"

function Get-ReleasePackageName {
    param(
        [Parameter(Mandatory = $true)][ValidatePattern('^[^\\/:*?"<>|]+$')][string]$PluginName,
        [Parameter(Mandatory = $true)][ValidatePattern('^[^\\/:*?"<>|]+$')][string]$Version,
        [switch]$IncludeDirectML
    )

    if ([string]::IsNullOrWhiteSpace($PluginName) -or [string]::IsNullOrWhiteSpace($Version)) {
        throw "PluginName and Version must not be blank."
    }
    $directMlPart = if ($IncludeDirectML) { "-directml" } else { "" }
    return "$PluginName-v$Version-windows-x64$directMlPart"
}

function Get-ReleaseInstallerBaseName {
    param(
        [Parameter(Mandatory = $true)][ValidatePattern('^[^\\/:*?"<>|]+$')][string]$PluginName,
        [Parameter(Mandatory = $true)][ValidatePattern('^[^\\/:*?"<>|]+$')][string]$Version,
        [switch]$IncludeDirectML
    )

    $packageName = Get-ReleasePackageName -PluginName $PluginName -Version $Version -IncludeDirectML:$IncludeDirectML
    return "$packageName-installer"
}

function Remove-ReleaseOutputWithSidecar {
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [Parameter(Mandatory = $true)][string]$OutputRoot
    )

    $rootFull = [IO.Path]::GetFullPath($OutputRoot)
    if ($rootFull -ne [IO.Path]::GetPathRoot($rootFull)) {
        $rootFull = $rootFull.TrimEnd([char[]]@('\', '/'))
    }
    $rootPrefix = $rootFull.TrimEnd([char[]]@('\', '/')) + [IO.Path]::DirectorySeparatorChar
    $outputFull = [IO.Path]::GetFullPath($Path)
    $targets = @($outputFull, "$outputFull.sha256")

    # Validate both paths and their existing ancestors before deleting either file.
    foreach ($target in $targets) {
        if (-not $target.StartsWith($rootPrefix, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove a release output outside OutputRoot: $target"
        }
        $current = $target
        while ($true) {
            if (Test-Path -LiteralPath $current) {
                $item = Get-Item -LiteralPath $current -Force
                if (($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0) {
                    throw "Refusing to remove a reparse-point release output: $current"
                }
                if ($current -eq $target -and $item.PSIsContainer) {
                    throw "Release output must be a file: $current"
                }
            }
            if ($current -eq $rootFull) { break }
            $current = [IO.Path]::GetDirectoryName($current)
        }
    }

    foreach ($target in $targets) {
        if (Test-Path -LiteralPath $target) {
            Remove-Item -LiteralPath $target -Force
        }
    }
}
