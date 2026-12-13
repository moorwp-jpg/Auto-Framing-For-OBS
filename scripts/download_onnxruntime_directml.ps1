#Requires -Version 7.0
param(
    [string]$Version = "1.24.4",
    [string]$Destination = "third_party/onnxruntime"
)

$ErrorActionPreference = "Stop"

. (Join-Path $PSScriptRoot "onnxruntime_directml_acquisition_common.ps1")
. (Join-Path $PSScriptRoot "artifact_integrity_common.ps1")

function Resolve-RequiredPath {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Path,

        [Parameter(Mandatory = $true)]
        [string]$Description
    )

    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        throw "$Description not found: $Path"
    }
    return (Resolve-Path -LiteralPath $Path).Path
}

$repoRoot = Resolve-Path (Join-Path $PSScriptRoot "..")
$destinationPath = Join-Path $repoRoot $Destination
$downloadDir = Join-Path $repoRoot "third_party/_downloads"
$packageName = "Microsoft.ML.OnnxRuntime.DirectML"
$runtimeArtifact = Get-PinnedArtifact -Id $packageName -Version $Version
$directMlPackageName = "Microsoft.AI.DirectML"
$transactionRoot = Join-Path $downloadDir ("directml-runtime-staging-" + [guid]::NewGuid().ToString("N"))

try {
    # Stage every input before touching the destination runtime.
    New-Item -ItemType Directory -Force -Path $transactionRoot | Out-Null
    $stagedBaseRuntime = Join-Path $transactionRoot "base-runtime"
    $stagedBaseRuntimeRelative = [System.IO.Path]::GetRelativePath($repoRoot, $stagedBaseRuntime)
    $global:LASTEXITCODE = 0
    & (Join-Path $PSScriptRoot "download_onnxruntime.ps1") -Version $Version -Destination $stagedBaseRuntimeRelative
    if ($LASTEXITCODE -ne 0) {
        throw "Base ONNX Runtime staging download failed with exit code $LASTEXITCODE."
    }

    $stagedIncludeRoot = Join-Path $stagedBaseRuntime "include"
    $stagedImportLibrary = Resolve-RequiredPath -Path (Join-Path $stagedBaseRuntime "lib/onnxruntime.lib") `
        -Description "Staged ONNX Runtime import library"
    $stagedHeaders = @(Get-ChildItem -LiteralPath $stagedIncludeRoot -Recurse -File)
    if ($stagedHeaders.Count -eq 0) {
        throw "Staged ONNX Runtime download did not contain headers."
    }

    $nupkgPath = Join-Path $downloadDir $runtimeArtifact.fileName
    $extractRoot = Join-Path $transactionRoot "$packageName.$Version"
    Write-Host "Downloading $packageName $Version..."
    [void](Save-VerifiedArtifact -Artifact $runtimeArtifact -DestinationPath $nupkgPath)
    Write-Host "Extracting $packageName.$Version.nupkg..."
    Expand-Archive -LiteralPath $nupkgPath -DestinationPath $extractRoot -Force

    $onnxRuntimeDll = Resolve-DirectMlPackageNativeFile -PackageRoot $extractRoot -FileName "onnxruntime.dll"
    $providerSharedDll = Resolve-BaseRuntimeFile -BaseRuntimeRoot $stagedBaseRuntime `
        -RelativePath "lib/onnxruntime_providers_shared.dll"
    $nuspecCandidates = @(Get-ChildItem -LiteralPath $extractRoot -File -Filter "*.nuspec")
    if ($nuspecCandidates.Count -ne 1) {
        throw "$packageName $Version must contain exactly one .nuspec metadata file; found $($nuspecCandidates.Count)."
    }
    $directMlVersion = Get-ManifestDirectMlVersion -NuspecPath $nuspecCandidates[0].FullName -RuntimeArtifact $runtimeArtifact

    $directMlArtifact = Get-PinnedArtifact -Id $directMlPackageName -Version $directMlVersion
    $directMlNupkgPath = Join-Path $downloadDir $directMlArtifact.fileName
    $directMlExtractRoot = Join-Path $transactionRoot "$directMlPackageName.$directMlVersion"
    Write-Host "Resolved $directMlPackageName $directMlVersion from $packageName metadata."
    Write-Host "Downloading $directMlPackageName $directMlVersion..."
    [void](Save-VerifiedArtifact -Artifact $directMlArtifact -DestinationPath $directMlNupkgPath)
    Write-Host "Extracting $directMlPackageName.$directMlVersion.nupkg..."
    Expand-Archive -LiteralPath $directMlNupkgPath -DestinationPath $directMlExtractRoot -Force
    $directMlDll = Resolve-DirectMlX64NativeDll -PackageRoot $directMlExtractRoot

    # Release packages encode ONNX Runtime's build date in the PE file version,
    # so match the requested major/minor release line. DirectML's dependency is
    # an exact NuGet version and therefore must match its full file-version prefix.
    $onnxRuntimeVersionPrefix = (($Version -split '\.')[0..1] -join '.') + '.'
    $onnxRuntimeDllArchitecture = Assert-X64PortableExecutable -Path $onnxRuntimeDll -Description "$packageName $Version onnxruntime.dll"
    $providerSharedDllArchitecture = Assert-X64PortableExecutable -Path $providerSharedDll -Description "ONNX Runtime $Version base provider DLL"
    $directMlDllArchitecture = Assert-X64PortableExecutable -Path $directMlDll -Description "$directMlPackageName $directMlVersion DirectML.dll"
    $onnxRuntimeDllVersion = Assert-FileVersionPrefix -Path $onnxRuntimeDll -ExpectedPrefix $onnxRuntimeVersionPrefix `
        -Description "$packageName $Version onnxruntime.dll"
    $providerSharedDllVersion = Assert-FileVersionPrefix -Path $providerSharedDll -ExpectedPrefix $onnxRuntimeVersionPrefix `
        -Description "ONNX Runtime $Version base provider DLL"
    $directMlDllVersion = Assert-FileVersionPrefix -Path $directMlDll -ExpectedPrefix $directMlVersion `
        -Description "$directMlPackageName $directMlVersion DirectML.dll"

    $fileEntries = New-Object System.Collections.Generic.List[object]
    foreach ($header in $stagedHeaders) {
        $relativeHeader = [System.IO.Path]::GetRelativePath($stagedBaseRuntime, $header.FullName)
        $fileEntries.Add((New-VerifiedRuntimeFileEntry -Source $header.FullName -RelativePath $relativeHeader `
                -Description "Staged ONNX Runtime header $($header.Name)"))
    }
    $fileEntries.Add((New-VerifiedRuntimeFileEntry -Source $stagedImportLibrary -RelativePath "lib/onnxruntime.lib" `
            -Description "Staged ONNX Runtime import library"))
    $fileEntries.Add((New-VerifiedRuntimeFileEntry -Source $onnxRuntimeDll -RelativePath "lib/onnxruntime.dll" `
            -Description "$packageName $Version win-x64 onnxruntime.dll"))
    $fileEntries.Add((New-VerifiedRuntimeFileEntry -Source $providerSharedDll -RelativePath "lib/onnxruntime_providers_shared.dll" `
            -Description "ONNX Runtime $Version Microsoft.ML.OnnxRuntime NuGet package provider DLL"))
    $fileEntries.Add((New-VerifiedRuntimeFileEntry -Source $directMlDll -RelativePath "lib/DirectML.dll" `
            -Description "$directMlPackageName $directMlVersion win-x64 DirectML.dll"))


    foreach ($fileName in @("LICENSE", "ThirdPartyNotices.txt")) {
        $file = @{
            Source = (Join-Path $extractRoot $fileName)
            RelativePath = $fileName
            Description = "$packageName $Version $fileName"
        }
        $fileEntries.Add((New-VerifiedRuntimeFileEntry @file))
    }
    foreach ($fileName in @("LICENSE.txt", "LICENSE-CODE.txt", "ThirdPartyNotices.txt")) {
        $file = @{
            Source = (Join-Path $directMlExtractRoot $fileName)
            RelativePath = "directml/$fileName"
            Description = "$directMlPackageName $directMlVersion $fileName"
        }
        $fileEntries.Add((New-VerifiedRuntimeFileEntry @file))
    }

    $matching = $true
    foreach ($entry in $fileEntries) {
        $installed = Join-Path $destinationPath $entry.RelativePath
        if (-not (Test-Path -LiteralPath $installed -PathType Leaf) -or
            (Get-FileHash -LiteralPath $installed -Algorithm SHA256).Hash.ToLowerInvariant() -cne $entry.Sha256) {
            $matching = $false
            break
        }
    }
    if ($matching) {
        Write-Host "Reusing installed DirectML runtime files matching verified packages."
    }
    else {
        [void](Install-TransactionalRuntimeFiles -FileEntries $fileEntries.ToArray() -DestinationRoot $destinationPath `
            -TransactionRoot $transactionRoot)
    }

    $requiredInstalledFiles = @(
        "include/onnxruntime_cxx_api.h",
        "lib/onnxruntime.lib",
        "lib/onnxruntime.dll",
        "lib/onnxruntime_providers_shared.dll",
        "lib/DirectML.dll",
        "LICENSE",
        "ThirdPartyNotices.txt",
        "directml/LICENSE.txt",
        "directml/LICENSE-CODE.txt",
        "directml/ThirdPartyNotices.txt"
    )
    foreach ($relativePath in $requiredInstalledFiles) {
        [void](Resolve-RequiredPath -Path (Join-Path $destinationPath $relativePath) -Description "Installed DirectML runtime file")
    }
    [void](Assert-X64PortableExecutable -Path (Join-Path $destinationPath "lib/onnxruntime.dll") -Description "Installed onnxruntime.dll")
    [void](Assert-X64PortableExecutable -Path (Join-Path $destinationPath "lib/onnxruntime_providers_shared.dll") -Description "Installed onnxruntime_providers_shared.dll")
    [void](Assert-X64PortableExecutable -Path (Join-Path $destinationPath "lib/DirectML.dll") -Description "Installed DirectML.dll")
    [void](Assert-FileVersionPrefix -Path (Join-Path $destinationPath "lib/onnxruntime.dll") -ExpectedPrefix $onnxRuntimeVersionPrefix -Description "Installed onnxruntime.dll")
    [void](Assert-FileVersionPrefix -Path (Join-Path $destinationPath "lib/onnxruntime_providers_shared.dll") -ExpectedPrefix $onnxRuntimeVersionPrefix -Description "Installed onnxruntime_providers_shared.dll")
    [void](Assert-FileVersionPrefix -Path (Join-Path $destinationPath "lib/DirectML.dll") -ExpectedPrefix $directMlVersion -Description "Installed DirectML.dll")

    Write-Host "DirectML ONNX Runtime installed transactionally at $destinationPath"
    Write-Host "Resolved dependency: $directMlPackageName $directMlVersion"
    Write-Host "Headers and import library provenance: Microsoft.ML.OnnxRuntime $Version NuGet package"
    Write-Host "onnxruntime.dll provenance: $packageName $Version runtimes/win-x64/native"
    Write-Host "onnxruntime_providers_shared.dll provenance: Microsoft.ML.OnnxRuntime $Version NuGet package"
    Write-Host "DirectML.dll provenance: $directMlPackageName $directMlVersion bin/x64-win"
    Write-Host "Verified architectures: onnxruntime.dll=$onnxRuntimeDllArchitecture, onnxruntime_providers_shared.dll=$providerSharedDllArchitecture, DirectML.dll=$directMlDllArchitecture"
    Write-Host "Verified file versions: onnxruntime.dll=$onnxRuntimeDllVersion, onnxruntime_providers_shared.dll=$providerSharedDllVersion, DirectML.dll=$directMlDllVersion"
    foreach ($entry in @($fileEntries | Where-Object { $_.RelativePath -in @("lib/onnxruntime.dll", "lib/onnxruntime_providers_shared.dll", "lib/DirectML.dll") })) {
        $installedHash = (Get-FileHash -LiteralPath (Join-Path $destinationPath $entry.RelativePath) -Algorithm SHA256).Hash.ToLowerInvariant()
        Write-Host "Verified SHA-256: $($entry.RelativePath) source=$($entry.Sha256) installed=$installedHash"
    }
}
finally {
    if (Test-Path -LiteralPath $transactionRoot) {
        Remove-Item -LiteralPath $transactionRoot -Recurse -Force
    }
}
