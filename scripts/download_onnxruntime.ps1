#Requires -Version 7.0
param(
    [string]$Version = "1.24.4",
    [string]$Destination = "third_party/onnxruntime"
)

$ErrorActionPreference = "Stop"

. (Join-Path $PSScriptRoot "artifact_integrity_common.ps1")
. (Join-Path $PSScriptRoot "onnxruntime_directml_acquisition_common.ps1")

$artifact = Get-PinnedArtifact -Id "onnxruntime-win-x64" -Version $Version
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$destinationPath = Join-Path $repoRoot $Destination
$downloadDir = Join-Path $repoRoot "third_party/_downloads"
$nupkgPath = Save-VerifiedArtifact -Artifact $artifact -DestinationPath (Join-Path $downloadDir $artifact.fileName)
$transactionRoot = Join-Path $downloadDir ("cpu-runtime-staging-" + [guid]::NewGuid().ToString("N"))

try {
    Write-Host "Extracting verified $($artifact.fileName)..."
    Expand-Archive -LiteralPath $nupkgPath -DestinationPath $transactionRoot
    foreach ($member in $artifact.members) {
        $memberPath = Join-Path $transactionRoot $member.path
        $description = "ONNX Runtime $Version package member $($member.path)"
        Assert-FileSha256 -Path $memberPath -Expected $member.sha256 -Description $description
        $size = (Get-Item -LiteralPath $memberPath).Length
        if ($size -ne $member.size) {
            throw "$description size mismatch: expected $($member.size); actual $size."
        }
    }

    $includeRoot = Join-Path $transactionRoot "build/native/include"
    $nativeRoot = Join-Path $transactionRoot "runtimes/win-x64/native"
    $requiredFiles = @(
        (Join-Path $includeRoot "onnxruntime_cxx_api.h")
        (Join-Path $nativeRoot "onnxruntime.lib")
        (Join-Path $nativeRoot "onnxruntime.dll")
    )
    foreach ($required in $requiredFiles) {
        if (-not (Test-Path -LiteralPath $required -PathType Leaf) -or (Get-Item -LiteralPath $required).Length -le 0) {
            throw "ONNX Runtime download did not produce required file: $required"
        }
    }

    $entries = @(
        foreach ($header in Get-ChildItem -LiteralPath $includeRoot -File -Filter "*.h") {
            New-VerifiedRuntimeFileEntry -Source $header.FullName -RelativePath "include/$($header.Name)" -Description "ONNX Runtime header $($header.Name)"
        }
        foreach ($nativeFile in Get-ChildItem -LiteralPath $nativeRoot -File) {
            New-VerifiedRuntimeFileEntry -Source $nativeFile.FullName -RelativePath "lib/$($nativeFile.Name)" -Description "ONNX Runtime native file $($nativeFile.Name)"
        }
        foreach ($notice in @("LICENSE", "ThirdPartyNotices.txt")) {
            New-VerifiedRuntimeFileEntry -Source (Join-Path $transactionRoot $notice) -RelativePath $notice -Description "ONNX Runtime $notice"
        }
    )
    [void](Install-TransactionalRuntimeTree -FileEntries $entries -DestinationRoot $destinationPath)
    Write-Host "ONNX Runtime installed and verified at $destinationPath"
}
finally {
    $downloadRoot = [IO.Path]::GetFullPath($downloadDir).TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    $cleanupPath = [IO.Path]::GetFullPath($transactionRoot)
    if (-not $cleanupPath.StartsWith($downloadRoot, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Refusing cleanup outside the download staging directory."
    }
    if (Test-Path -LiteralPath $cleanupPath) {
        Remove-Item -LiteralPath $cleanupPath -Recurse -Force
    }
}
