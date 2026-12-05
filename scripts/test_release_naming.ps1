[CmdletBinding()]
param()

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "release_naming_common.ps1")

function Assert-Equal($Actual, $Expected, [string]$Description) {
    if ($Actual -cne $Expected) { throw "$Description expected '$Expected'; actual '$Actual'." }
    Write-Host "PASS: $Description"
}

function Assert-Fails([scriptblock]$Action, [string]$Pattern, [string]$Description) {
    try { & $Action | Out-Null }
    catch {
        if ($_.Exception.Message -notmatch $Pattern) { throw "$Description failed for an unexpected reason: $($_.Exception.Message)" }
        Write-Host "PASS: $Description"
        return
    }
    throw "$Description unexpectedly succeeded."
}

Assert-Equal (Get-ReleasePackageName -PluginName obs-auto-framing -Version 0.3.0) "obs-auto-framing-v0.3.0-windows-x64" "CPU package name"
Assert-Equal (Get-ReleasePackageName -PluginName obs-auto-framing -Version 0.3.0 -IncludeDirectML) "obs-auto-framing-v0.3.0-windows-x64-directml" "DirectML package name"
Assert-Equal (Get-ReleaseInstallerBaseName -PluginName obs-auto-framing -Version 0.3.0) "obs-auto-framing-v0.3.0-windows-x64-installer" "CPU installer name"
Assert-Equal (Get-ReleaseInstallerBaseName -PluginName obs-auto-framing -Version 0.3.0 -IncludeDirectML) "obs-auto-framing-v0.3.0-windows-x64-directml-installer" "DirectML installer name"
Assert-Fails { Get-ReleasePackageName -PluginName "bad/name" -Version 0.3.0 } "validate|pattern" "package name rejects path separators"
Assert-Fails { Get-ReleaseInstallerBaseName -PluginName obs-auto-framing -Version 'bad\version' } "validate|pattern" "installer version rejects path separators"

$testRoot = Join-Path ([IO.Path]::GetTempPath()) ("release-naming-" + [guid]::NewGuid().ToString("N"))
$outputRoot = Join-Path $testRoot "output"
$junction = Join-Path $outputRoot "reparse.zip.sha256"
try {
    New-Item -ItemType Directory -Path $outputRoot | Out-Null
    $zip = Join-Path $outputRoot "release.zip"
    $sibling = Join-Path $outputRoot "keep.txt"
    Set-Content -LiteralPath $sibling -Value "keep"
    Set-Content -LiteralPath $zip -Value "zip"
    Set-Content -LiteralPath "$zip.sha256" -Value "checksum"
    Remove-ReleaseOutputWithSidecar -Path $zip -OutputRoot $outputRoot
    Assert-Equal (Test-Path -LiteralPath $zip) $false "output removed"
    Assert-Equal (Test-Path -LiteralPath "$zip.sha256") $false "sidecar removed"
    Assert-Equal (Get-Content -LiteralPath $sibling) "keep" "sibling untouched"
    Set-Content -LiteralPath "$zip.sha256" -Value "orphan"
    Remove-ReleaseOutputWithSidecar -Path $zip -OutputRoot $outputRoot
    Assert-Equal (Test-Path -LiteralPath "$zip.sha256") $false "lone sidecar removed"

    $outside = Join-Path $testRoot "outside.zip"
    Set-Content -LiteralPath $outside -Value "outside"
    Set-Content -LiteralPath "$outside.sha256" -Value "outside checksum"
    Assert-Fails { Remove-ReleaseOutputWithSidecar -Path $outside -OutputRoot $outputRoot } "outside OutputRoot" "outside path rejected"
    Assert-Equal (Get-Content -LiteralPath $outside) "outside" "outside output preserved"
    Assert-Equal (Get-Content -LiteralPath "$outside.sha256") "outside checksum" "outside sidecar preserved"

    $linkTarget = Join-Path $testRoot "link-target"
    New-Item -ItemType Directory -Path $linkTarget | Out-Null
    Set-Content -LiteralPath (Join-Path $linkTarget "keep.txt") -Value "target"
    $reparseOutput = Join-Path $outputRoot "reparse.zip"
    Set-Content -LiteralPath $reparseOutput -Value "preserve output"
    New-Item -ItemType Junction -Path $junction -Target $linkTarget | Out-Null
    Assert-Fails { Remove-ReleaseOutputWithSidecar -Path $reparseOutput -OutputRoot $outputRoot } "reparse-point" "reparse sidecar rejected before output deletion"
    Assert-Equal (Get-Content -LiteralPath $reparseOutput) "preserve output" "pair validation precedes deletion"
    Assert-Equal (Get-Content -LiteralPath (Join-Path $linkTarget "keep.txt")) "target" "reparse target untouched"
}
finally {
    if (Test-Path -LiteralPath $junction) { [IO.Directory]::Delete($junction) }
    $resolvedTestRoot = [IO.Path]::GetFullPath($testRoot)
    $tempPrefix = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    if (-not $resolvedTestRoot.StartsWith($tempPrefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Test cleanup must remain under the temporary directory."
    }
    if (Test-Path -LiteralPath $resolvedTestRoot) { Remove-Item -LiteralPath $resolvedTestRoot -Recurse -Force }
}
Write-Host "Release naming and sidecar tests passed."
