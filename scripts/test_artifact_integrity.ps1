[CmdletBinding()]
param()

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$testRoot = [IO.Path]::GetFullPath((Join-Path $repositoryRoot "out/artifact-integrity-test"))
$rootPrefix = $repositoryRoot.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
if (-not $testRoot.StartsWith($rootPrefix, [StringComparison]::OrdinalIgnoreCase)) {
    throw "Test output must remain within the repository."
}
. (Join-Path $PSScriptRoot "artifact_integrity_common.ps1")

# No negative test can accidentally reach the network, including the actual model entry.
function Invoke-WebRequest { throw "Network is prohibited in offline artifact tests." }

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

function Test-ManifestCopy($Entries, [string]$Pattern, [string]$Description) {
    $copyRoot = Join-Path $testRoot ([guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Path $copyRoot | Out-Null
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot "artifact_integrity_common.ps1") -Destination $copyRoot
    ConvertTo-Json -InputObject @($Entries) -Depth 8 | Set-Content -LiteralPath (Join-Path $copyRoot "artifact_manifest.json") -Encoding utf8
    Assert-Fails {
        & {
            param($Directory)
            . (Join-Path $Directory "artifact_integrity_common.ps1")
            Get-PinnedArtifact -Id "fixture" -Version "1"
        } $copyRoot
    } $Pattern $Description
}


function Set-PackageFixtureFile {
    param([string]$Path, [byte[]]$Bytes)
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Path) | Out-Null
    [IO.File]::WriteAllBytes($Path, $Bytes)
}

if (Test-Path -LiteralPath $testRoot) { Remove-Item -LiteralPath $testRoot -Recurse -Force }
try {
    New-Item -ItemType Directory -Path $testRoot | Out-Null
    $source = Join-Path $testRoot "source.bin"
    [IO.File]::WriteAllBytes($source, [byte[]](1, 2, 3, 4))
    $hash = (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash.ToLowerInvariant()
    $artifact = [pscustomobject]@{ id = "fixture"; version = "1"; url = "https://example.invalid/fixture"; fileName = "fixture.bin"; sha256 = $hash; size = 4; confirmation = @("orchestrator-prior") }
    $download = { param($Url, $Path) Copy-Item -LiteralPath $source -Destination $Path -Force }
    $destination = Join-Path $testRoot "accepted.bin"
    [void](Save-VerifiedArtifact -Artifact $artifact -DestinationPath $destination -Downloader $download)
    Assert-FileSha256 -Path $destination -Expected $hash -Description "accepted fixture"
    Write-Host "PASS: correct artifact accepted"

    $badDownload = { param($Url, $Path) [IO.File]::WriteAllBytes($Path, [byte[]](4, 3, 2, 1)) }
    $wrong = Join-Path $testRoot "wrong.bin"
    Assert-Fails { Save-VerifiedArtifact -Artifact $artifact -DestinationPath $wrong -Downloader $badDownload } "expected SHA-256 $hash.*actual SHA-256" "wrong hash rejected"
    Assert-Equal (Test-Path -LiteralPath $wrong) $false "wrong hash leaves no destination"
    [IO.File]::WriteAllBytes($wrong, [byte[]](99, 98))
    $seededHash = (Get-FileHash -LiteralPath $wrong -Algorithm SHA256).Hash.ToLowerInvariant()
    Assert-Fails { Save-VerifiedArtifact -Artifact $artifact -DestinationPath $wrong -Downloader $badDownload } "integrity mismatch" "wrong hash preserves existing destination"
    Assert-FileSha256 -Path $wrong -Expected $seededHash -Description "preserved existing destination"
    Write-Host "PASS: existing destination preserved byte for byte"
    Assert-Fails {
        Save-VerifiedArtifact -Artifact $artifact -DestinationPath $wrong -Downloader { throw "Injected transfer failure" }
    } "expected SHA-256 .*actual SHA-256 <unavailable>.*Injected transfer failure" "transfer failure retains expected and unavailable actual values"
    Assert-FileSha256 -Path $wrong -Expected $seededHash -Description "transfer failure preserves existing destination"
    [void](Save-VerifiedArtifact -Artifact $artifact -DestinationPath $wrong -Downloader $download)
    Assert-FileSha256 -Path $wrong -Expected $hash -Description "verified replacement"
    Write-Host "PASS: existing mismatched destination replaced only by a verified download"

    $shortDownload = { param($Url, $Path) [IO.File]::WriteAllBytes($Path, [byte[]](1)) }
    Assert-Fails { Save-VerifiedArtifact -Artifact $artifact -DestinationPath (Join-Path $testRoot "short.bin") -Downloader $shortDownload } "size 4; actual SHA-256 .*size 1" "size mismatch rejected"
    Assert-Equal (Test-Path -LiteralPath (Join-Path $testRoot "short.bin")) $false "size mismatch leaves no destination"
    $script:downloadCalls = 0
    [void](Save-VerifiedArtifact -Artifact $artifact -DestinationPath $destination -Downloader {
            param($Url, $Path)
            ++$script:downloadCalls
            throw "Matching artifact must not be downloaded."
        })
    Assert-Equal $script:downloadCalls 0 "matching artifact reused without downloader"
    Assert-Equal @(Get-ChildItem -LiteralPath $testRoot -Filter ".artifact-*.download").Count 0 "temporary downloads removed"

    $modelRoot = Join-Path $testRoot "models"
    New-Item -ItemType Directory -Path $modelRoot | Out-Null
    $modelPath = Join-Path $modelRoot "yolox_nano.onnx"
    [IO.File]::WriteAllBytes($modelPath, [byte[]](42))
    $modelHash = (Get-FileHash -LiteralPath $modelPath -Algorithm SHA256).Hash.ToLowerInvariant()
    Assert-Fails {
        & (Join-Path $PSScriptRoot "download_yolox_model.ps1") -Model nano -DestinationDir "out/artifact-integrity-test/models"
    } "yolox_nano.onnx SHA-256 mismatch: expected .*actual $modelHash" "actual model entry rejects mismatched model without Force"
    Assert-FileSha256 -Path $modelPath -Expected $modelHash -Description "rejected model unchanged"
    Assert-Fails { Get-PinnedArtifact -Id "onnxruntime-win-x64" -Version "99.0.0" } "No pinned SHA-256 for onnxruntime-win-x64 99.0.0; add a reviewed entry to scripts/artifact_manifest.json." "unpinned version rejected"

    $entry = @{ id = "fixture"; version = "1"; url = "http://example.invalid/fixture"; fileName = "fixture.bin"; sha256 = $hash; size = 4; confirmation = @("orchestrator-prior") }
    Test-ManifestCopy @($entry) "URL must use https" "http manifest URL rejected"
    $entry.url = "https://example.invalid/fixture"
    $entry.sha256 = "not-a-hash"
    Test-ManifestCopy @($entry) "64 lowercase hexadecimal" "bad manifest hash rejected"
    $entry.sha256 = $hash
    Test-ManifestCopy @($entry, $entry) "duplicate id\+version" "duplicate manifest entry rejected"
    $entry.size = 0
    Test-ManifestCopy @($entry) "positive integer" "non-positive manifest size rejected"


    # Synthetic packaging pins are isolated to this explicit test manifest.
    $cpuPackageRoot = Join-Path $testRoot "cpu-package"
    $dmlPackageRoot = Join-Path $testRoot "dml-package"
    $cpuBytes = [byte[]](11, 12, 13)
    $dmlBytes = [byte[]](21, 22, 23)
    $directMlBytes = [byte[]](31, 32, 33)
    $providerBytes = [byte[]](41, 42, 43)
    $modelBytes = [byte[]](51, 52, 53)
    $pluginName = "fixture-plugin"
    $runtimeRelative = "obs-plugins/64bit/onnxruntime.dll"
    $directMlRelative = "obs-plugins/64bit/DirectML.dll"
    $providerRelative = "obs-plugins/64bit/onnxruntime_providers_shared.dll"
    $modelRelative = "data/obs-plugins/$pluginName/models/yolox_tiny.onnx"
    Set-PackageFixtureFile (Join-Path $cpuPackageRoot $runtimeRelative) $cpuBytes
    Set-PackageFixtureFile (Join-Path $cpuPackageRoot $modelRelative) $modelBytes
    Set-PackageFixtureFile (Join-Path $dmlPackageRoot $runtimeRelative) $dmlBytes
    Set-PackageFixtureFile (Join-Path $dmlPackageRoot $directMlRelative) $directMlBytes
    Set-PackageFixtureFile (Join-Path $dmlPackageRoot $providerRelative) $providerBytes
    Set-PackageFixtureFile (Join-Path $dmlPackageRoot $modelRelative) $modelBytes
    $cpuHash = (Get-FileHash (Join-Path $cpuPackageRoot $runtimeRelative)).Hash.ToLowerInvariant()
    $dmlHash = (Get-FileHash (Join-Path $dmlPackageRoot $runtimeRelative)).Hash.ToLowerInvariant()
    $directMlHash = (Get-FileHash (Join-Path $dmlPackageRoot $directMlRelative)).Hash.ToLowerInvariant()
    $providerHash = (Get-FileHash (Join-Path $dmlPackageRoot $providerRelative)).Hash.ToLowerInvariant()
    $modelHash = (Get-FileHash (Join-Path $cpuPackageRoot $modelRelative)).Hash.ToLowerInvariant()
    $syntheticManifest = @(
        [ordered]@{
            id = "onnxruntime-win-x64"; version = "1.18.1"; url = "https://example.invalid/cpu.zip"
            fileName = "cpu.zip"; sha256 = $hash; size = 4; confirmation = @("orchestrator-prior")
            members = @(
                @{ path = "cpu/onnxruntime.dll"; role = "onnxruntime-cpu"; sha256 = $cpuHash; size = 3 },
                @{ path = "cpu/providers_shared.dll"; role = "onnxruntime-providers-shared"; sha256 = $providerHash; size = 3 }
            )
        },
        [ordered]@{
            id = "Microsoft.ML.OnnxRuntime.DirectML"; version = "1.18.1"; directmlVersion = "1.14.1"
            url = "https://example.invalid/dml.nupkg"; fileName = "dml.nupkg"; sha256 = $hash; size = 4; confirmation = @("orchestrator-prior")
            members = @(@{ path = "dml/onnxruntime.dll"; role = "onnxruntime-directml"; sha256 = $dmlHash; size = 3 })
        },
        [ordered]@{
            id = "Microsoft.AI.DirectML"; version = "1.14.1"; url = "https://example.invalid/directml.nupkg"
            fileName = "directml.nupkg"; sha256 = $hash; size = 4; confirmation = @("orchestrator-prior")
            members = @(@{ path = "dml/DirectML.dll"; role = "directml"; sha256 = $directMlHash; size = 3 })
        },
        [ordered]@{
            id = "fixture-yolox"; version = "1"; url = "https://example.invalid/yolox_tiny.onnx"
            fileName = "yolox_tiny.onnx"; sha256 = $modelHash; size = 3; confirmation = @("orchestrator-prior")
        }
    )

    $testManifestPath = Join-Path $testRoot "package-manifest.json"
    ConvertTo-Json -InputObject $syntheticManifest -Depth 10 | Set-Content -LiteralPath $testManifestPath -Encoding utf8

    Assert-PackagedArtifactPins -Root $cpuPackageRoot -PluginName $pluginName -ManifestPath $testManifestPath
    Write-Host "PASS: synthetic CPU package accepted"
    Assert-PackagedArtifactPins -Root $dmlPackageRoot -PluginName $pluginName -IncludeDirectML -ManifestPath $testManifestPath
    Write-Host "PASS: synthetic DirectML package accepted"

    Set-PackageFixtureFile (Join-Path $cpuPackageRoot $runtimeRelative) $dmlBytes
    Assert-Fails {
        Assert-PackagedArtifactPins -Root $cpuPackageRoot -PluginName $pluginName -ManifestPath $testManifestPath
    } "onnxruntime.dll.*role onnxruntime-cpu; expected SHA-256 $cpuHash; actual SHA-256 $dmlHash" "CPU package rejects DirectML-role ONNX Runtime"
    Set-PackageFixtureFile (Join-Path $cpuPackageRoot $runtimeRelative) $cpuBytes

    Set-PackageFixtureFile (Join-Path $dmlPackageRoot $runtimeRelative) $cpuBytes
    Assert-Fails {
        Assert-PackagedArtifactPins -Root $dmlPackageRoot -PluginName $pluginName -IncludeDirectML -ManifestPath $testManifestPath
    } "onnxruntime.dll.*role onnxruntime-directml; expected SHA-256 $dmlHash; actual SHA-256 $cpuHash" "DirectML package rejects CPU-role ONNX Runtime"
    Set-PackageFixtureFile (Join-Path $dmlPackageRoot $runtimeRelative) $dmlBytes

    Set-PackageFixtureFile (Join-Path $dmlPackageRoot $directMlRelative) ([byte[]](99))
    Assert-Fails {
        Assert-PackagedArtifactPins -Root $dmlPackageRoot -PluginName $pluginName -IncludeDirectML -ManifestPath $testManifestPath
    } "DirectML.dll.*role directml; expected SHA-256 $directMlHash; actual SHA-256" "wrong DirectML DLL rejected"
    Set-PackageFixtureFile (Join-Path $dmlPackageRoot $directMlRelative) $directMlBytes

    Set-PackageFixtureFile (Join-Path $dmlPackageRoot $providerRelative) ([byte[]](98))
    Assert-Fails {
        Assert-PackagedArtifactPins -Root $dmlPackageRoot -PluginName $pluginName -IncludeDirectML -ManifestPath $testManifestPath
    } "onnxruntime_providers_shared.dll.*role onnxruntime-providers-shared; expected SHA-256 $providerHash; actual SHA-256" "wrong providers shared DLL rejected"
    Set-PackageFixtureFile (Join-Path $dmlPackageRoot $providerRelative) $providerBytes

    Set-PackageFixtureFile (Join-Path $cpuPackageRoot $modelRelative) ([byte[]](97))
    Assert-Fails {
        Assert-PackagedArtifactPins -Root $cpuPackageRoot -PluginName $pluginName -ManifestPath $testManifestPath
    } "yolox_tiny.onnx.*pin yolox_tiny.onnx; expected SHA-256 $modelHash; actual SHA-256" "tampered YOLOX model rejected"
    Set-PackageFixtureFile (Join-Path $cpuPackageRoot $modelRelative) $modelBytes
    Set-PackageFixtureFile (Join-Path $cpuPackageRoot "data/obs-plugins/$pluginName/models/other_model.onnx") ([byte[]](96))
    Assert-PackagedArtifactPins -Root $cpuPackageRoot -PluginName $pluginName -ManifestPath $testManifestPath
    Write-Host "PASS: unpinned non-YOLOX model ignored"

    $zipPath = Join-Path $testRoot "package.zip"
    Compress-Archive -Path (Join-Path $dmlPackageRoot "*") -DestinationPath $zipPath
    Assert-ZipArtifactPins -ZipPath $zipPath -PluginName $pluginName -IncludeDirectML -ManifestPath $testManifestPath
    Write-Host "PASS: synthetic DirectML ZIP entry streams accepted"
    $archive = [IO.Compression.ZipFile]::Open($zipPath, [IO.Compression.ZipArchiveMode]::Update)
    try {
        $archive.GetEntry($runtimeRelative).Delete()
        $replacementEntry = $archive.CreateEntry($runtimeRelative)
        $stream = $replacementEntry.Open()
        try { $stream.Write([byte[]](95), 0, 1) } finally { $stream.Dispose() }
    }
    finally { $archive.Dispose() }
    Assert-Fails {
        Assert-ZipArtifactPins -ZipPath $zipPath -PluginName $pluginName -IncludeDirectML -ManifestPath $testManifestPath
    } "onnxruntime.dll.*role onnxruntime-directml; expected SHA-256 $dmlHash; actual SHA-256" "ZIP alteration after staging rejected"
    Assert-PackagedArtifactPins -Root $dmlPackageRoot -PluginName $pluginName -IncludeDirectML -ManifestPath $testManifestPath
    Write-Host "PASS: ZIP alteration leaves the separately checked staging input unchanged"

    $entry.size = 4
    $member = @{ path = "bin/runtime.dll"; role = "unknown-role"; sha256 = $hash; size = 4 }
    $entry.members = @($member)
    Test-ManifestCopy @($entry) "known role" "unknown member role rejected"
    $member.role = "onnxruntime-cpu"
    $member.path = "../runtime.dll"
    Test-ManifestCopy @($entry) "relative path without" "parent traversal member path rejected"
    $member.path = "bin/runtime.dll"
    $member.sha256 = "bad-hash"
    Test-ManifestCopy @($entry) "member SHA-256.*64 lowercase" "bad member hash rejected"
    $member.sha256 = $hash
    $entry.members = @($member, $member)
    Test-ManifestCopy @($entry) "duplicate member path" "duplicate member path rejected"
    $entry.members = @($member)
    $member.size = 0
    Test-ManifestCopy @($entry) "member size must be a positive integer" "non-positive member size rejected"

    $manifest = @(Get-Content -LiteralPath (Join-Path $PSScriptRoot "artifact_manifest.json") -Raw | ConvertFrom-Json)
    Assert-Equal $manifest.Count 6 "checked-in manifest contains six confirmed entries"
    foreach ($pin in $manifest) {
        $selected = Get-PinnedArtifact -Id $pin.id -Version $pin.version
        Assert-Equal $selected.sha256 $pin.sha256 "checked-in manifest validates $($pin.id)"
    }
    & (Join-Path $PSScriptRoot "test_runtime_sets.ps1")
    Write-Host "Artifact integrity offline tests passed."
}
finally {
    if (Test-Path -LiteralPath $testRoot) { Remove-Item -LiteralPath $testRoot -Recurse -Force }
}
