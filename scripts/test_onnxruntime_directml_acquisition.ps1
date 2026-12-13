[CmdletBinding()]
param()

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot "..")).Path
$testRoot = Join-Path $repositoryRoot "out/test/onnxruntime-directml-acquisition"
. (Join-Path $PSScriptRoot "onnxruntime_directml_acquisition_common.ps1")

function Assert-Equal {
    param([string]$Actual, [string]$Expected, [string]$Name)
    if ($Actual -cne $Expected) { throw "$Name expected '$Expected', got '$Actual'." }
    Write-Host "PASS: $Name"
}

function Assert-Fails {
    param([scriptblock]$Action, [string]$Expected, [string]$Name)
    try {
        & $Action | Out-Null
    }
    catch {
        if ($_.Exception.Message -notmatch $Expected) {
            throw "$Name failed for an unexpected reason: $($_.Exception.Message)"
        }
        Write-Host "PASS: $Name"
        return
    }
    throw "$Name unexpectedly succeeded."
}

function Write-Nuspec {
    param([string]$Path, [string[]]$Dependencies)
    $dependencyXml = ($Dependencies | ForEach-Object { "<dependency id=`"Microsoft.AI.DirectML`" version=`"$_`" />" }) -join ""
    "<package><metadata><dependencies>$dependencyXml</dependencies></metadata></package>" | Set-Content -LiteralPath $Path -Encoding utf8
}

function Write-Bytes {
    param([string]$Path, [byte[]]$Bytes)
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Path) | Out-Null
    [System.IO.File]::WriteAllBytes($Path, $Bytes)
}

function Assert-FileHash {
    param([string]$Path, [string]$ExpectedHash, [string]$Name)
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "$Name is missing: $Path" }
    Assert-Equal (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() $ExpectedHash $Name
}

function New-RuntimeEntry {
    param([string]$Source, [string]$RelativePath, [string]$Description)
    return New-VerifiedRuntimeFileEntry -Source $Source -RelativePath $RelativePath -Description $Description
}


function Get-TreeFingerprint {
    param([string]$Root, [switch]$IncludeTimes)
    $rows = @(Get-ChildItem -LiteralPath $Root -Recurse -File -Force | ForEach-Object {
            $row = [ordered]@{
                relative = [IO.Path]::GetRelativePath($Root, $_.FullName).Replace('\', '/')
                sha256 = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
            }
            if ($IncludeTimes) { $row.writeTime = $_.LastWriteTimeUtc.ToFileTimeUtc().ToString() }
            [pscustomobject]$row
        } | Sort-Object relative)
    return ConvertTo-Json -InputObject $rows -Compress
}

if (Test-Path -LiteralPath $testRoot) { Remove-Item -LiteralPath $testRoot -Recurse -Force }
try {
    New-Item -ItemType Directory -Force -Path $testRoot | Out-Null
    $nuspec = Join-Path $testRoot "fixture.nuspec"

    Write-Nuspec -Path $nuspec -Dependencies @("1.14.1")
    Assert-Equal (Get-ExactNuGetDependencyVersion -NuspecPath $nuspec -PackageId "microsoft.ai.directml") "1.14.1" "plain exact dependency accepted"
    Write-Nuspec -Path $nuspec -Dependencies @("[1.14.1]")
    Assert-Equal (Get-ExactNuGetDependencyVersion -NuspecPath $nuspec -PackageId "Microsoft.AI.DirectML") "1.14.1" "bracketed exact dependency accepted"
    @'
<package><metadata><dependencies>
  <group targetFramework="native0.0"><dependency id="Microsoft.AI.DirectML" version="1.14.1" /></group>
  <group targetFramework=".NETCoreApp0.0"><dependency id="Microsoft.AI.DirectML" version="1.14.1" /></group>
</dependencies></metadata></package>
'@ | Set-Content -LiteralPath $nuspec -Encoding utf8
    Assert-Equal (Get-ExactNuGetDependencyVersion -NuspecPath $nuspec -PackageId "Microsoft.AI.DirectML") "1.14.1" "identical framework-group dependency accepted"
    "<package><metadata><dependencies><dependency id=`"Other`" version=`"1.0.0`" /></dependencies></metadata></package>" | Set-Content -LiteralPath $nuspec -Encoding utf8
    Assert-Fails { Get-ExactNuGetDependencyVersion -NuspecPath $nuspec -PackageId "Microsoft.AI.DirectML" } "exactly one" "missing dependency rejected"
    Write-Nuspec -Path $nuspec -Dependencies @("1.14.1", "1.14.1")
    Assert-Fails { Get-ExactNuGetDependencyVersion -NuspecPath $nuspec -PackageId "Microsoft.AI.DirectML" } "exactly one" "duplicate dependency rejected"
    Write-Nuspec -Path $nuspec -Dependencies @("[1.14.1,2.0.0)")
    Assert-Fails { Get-ExactNuGetDependencyVersion -NuspecPath $nuspec -PackageId "Microsoft.AI.DirectML" } "plain or bracketed exact" "ranged dependency rejected"
    Write-Nuspec -Path $nuspec -Dependencies @("1.*")
    Assert-Fails { Get-ExactNuGetDependencyVersion -NuspecPath $nuspec -PackageId "Microsoft.AI.DirectML" } "plain or bracketed exact" "floating dependency rejected"
    Write-Nuspec -Path $nuspec -Dependencies @("not-a-version")
    Assert-Fails { Get-ExactNuGetDependencyVersion -NuspecPath $nuspec -PackageId "Microsoft.AI.DirectML" } "malformed" "malformed dependency rejected"

    $packageRoot = Join-Path $testRoot "package"
    $sourceDll = Join-Path $packageRoot "bin/x64-win/DirectML.dll"
    Write-Bytes -Path $sourceDll -Bytes ([byte[]](1, 2, 3, 4))
    Assert-Equal (Resolve-DirectMlX64NativeDll -PackageRoot $packageRoot) (Resolve-Path -LiteralPath $sourceDll).Path "package-contract x64 DLL selected"
    Write-Bytes -Path (Join-Path $packageRoot "bin/x86-win/DirectML.dll") -Bytes ([byte[]](5))
    Write-Bytes -Path (Join-Path $packageRoot "bin/arm64-win/DirectML.dll") -Bytes ([byte[]](6))
    Assert-Equal (Resolve-DirectMlX64NativeDll -PackageRoot $packageRoot) (Resolve-Path -LiteralPath $sourceDll).Path "contract path wins over other architectures"

    $missingRoot = Join-Path $testRoot "missing-package"
    Write-Bytes -Path (Join-Path $missingRoot "bin/x86-win/DirectML.dll") -Bytes ([byte[]](7))
    Assert-Fails { Resolve-DirectMlX64NativeDll -PackageRoot $missingRoot } "required win-x64" "x86-only layout rejected"
    Write-Bytes -Path (Join-Path $missingRoot "bin/arm64-win/DirectML.dll") -Bytes ([byte[]](8))
    Assert-Fails { Resolve-DirectMlX64NativeDll -PackageRoot $missingRoot } "required win-x64" "ARM-only layout rejected"
    $ambiguousRoot = Join-Path $testRoot "ambiguous-package"
    Write-Bytes -Path (Join-Path $ambiguousRoot "a/win-x64/DirectML.dll") -Bytes ([byte[]](9))
    Write-Bytes -Path (Join-Path $ambiguousRoot "b/win-x64/DirectML.dll") -Bytes ([byte[]](10))
    Assert-Fails { Resolve-DirectMlX64NativeDll -PackageRoot $ambiguousRoot } "ambiguous" "ambiguous x64 layouts rejected"

    $directRuntimeRoot = Join-Path $testRoot "direct-runtime-package"
    $directOnnx = Join-Path $directRuntimeRoot "runtimes/win-x64/native/onnxruntime.dll"
    Write-Bytes -Path $directOnnx -Bytes ([byte[]](11, 12))
    Assert-Fails { Resolve-DirectMlPackageNativeFile -PackageRoot $directRuntimeRoot -FileName "missing.dll" } "exactly one" "missing DirectML package file rejected"

    $baseRuntimeRoot = Join-Path $testRoot "base-runtime-package"
    $baseProvider = Join-Path $baseRuntimeRoot "lib/onnxruntime_providers_shared.dll"
    Write-Bytes -Path $baseProvider -Bytes ([byte[]](13, 14))
    Assert-Equal (Resolve-BaseRuntimeFile -BaseRuntimeRoot $baseRuntimeRoot -RelativePath "lib/onnxruntime_providers_shared.dll") `
        (Resolve-Path -LiteralPath $baseProvider).Path "provider DLL selected from version-matched base package"

    $destinationRoot = Join-Path $testRoot "installed"
    $destinationDirectMl = Join-Path $destinationRoot "lib/DirectML.dll"
    $destinationProvider = Join-Path $destinationRoot "lib/onnxruntime_providers_shared.dll"
    $destinationOnnx = Join-Path $destinationRoot "lib/onnxruntime.dll"
    $unrelated = Join-Path $destinationRoot "keep.txt"
    Write-Bytes -Path $destinationDirectMl -Bytes ([byte[]](99))
    Write-Bytes -Path $destinationProvider -Bytes ([byte[]](98))
    Write-Bytes -Path $destinationOnnx -Bytes ([byte[]](97))
    Write-Bytes -Path $unrelated -Bytes ([byte[]](96))
    $seededDirectMlHash = (Get-FileHash -LiteralPath $destinationDirectMl -Algorithm SHA256).Hash.ToLowerInvariant()
    $seededProviderHash = (Get-FileHash -LiteralPath $destinationProvider -Algorithm SHA256).Hash.ToLowerInvariant()
    $seededOnnxHash = (Get-FileHash -LiteralPath $destinationOnnx -Algorithm SHA256).Hash.ToLowerInvariant()
    $seededUnrelatedHash = (Get-FileHash -LiteralPath $unrelated -Algorithm SHA256).Hash.ToLowerInvariant()

    Assert-Fails { Get-ExactNuGetDependencyVersion -NuspecPath $nuspec -PackageId "Microsoft.AI.DirectML" } "malformed" "failed metadata resolution leaves destination untouched"
    Assert-FileHash $destinationDirectMl $seededDirectMlHash "metadata failure preserves seeded DirectML DLL"
    Assert-Fails { Resolve-DirectMlX64NativeDll -PackageRoot $missingRoot } "required win-x64" "missing dependency DLL leaves destination untouched"
    Assert-FileHash $destinationDirectMl $seededDirectMlHash "missing dependency DLL preserves seeded destination"
    $providerMissingRoot = Join-Path $testRoot "provider-missing-base-package"
    Write-Bytes -Path (Join-Path $providerMissingRoot "lib/onnxruntime.dll") -Bytes ([byte[]](15))
    Assert-Fails { Resolve-BaseRuntimeFile -BaseRuntimeRoot $providerMissingRoot -RelativePath "lib/onnxruntime_providers_shared.dll" } "missing required file" "missing base provider DLL leaves destination untouched"
    Assert-FileHash $destinationProvider $seededProviderHash "missing provider preserves seeded destination"

    $mismatchedProviderEntry = New-RuntimeEntry -Source $baseProvider -RelativePath "lib/onnxruntime_providers_shared.dll" -Description "Base package provider"
    Write-Bytes -Path $baseProvider -Bytes ([byte[]](16, 17))
    Assert-Fails { Install-TransactionalRuntimeFiles -FileEntries @($mismatchedProviderEntry) -DestinationRoot $destinationRoot -TransactionRoot (Join-Path $testRoot "mismatched-transaction") } "source hash changed" "mismatched base provider is rejected before installation"
    Assert-FileHash $destinationProvider $seededProviderHash "mismatched base provider preserves seeded destination"
    Write-Bytes -Path $baseProvider -Bytes ([byte[]](13, 14))

    $entries = @(
        (New-RuntimeEntry -Source $directOnnx -RelativePath "lib/onnxruntime.dll" -Description "DirectML package ONNX Runtime"),
        (New-RuntimeEntry -Source $baseProvider -RelativePath "lib/onnxruntime_providers_shared.dll" -Description "Version-matched base package provider"),
        (New-RuntimeEntry -Source $sourceDll -RelativePath "lib/DirectML.dll" -Description "DirectML dependency")
    )
    $transactionRoot = Join-Path $testRoot "transactions"
    [void](Install-TransactionalRuntimeFiles -FileEntries $entries -DestinationRoot $destinationRoot -TransactionRoot $transactionRoot)
    Assert-FileHash $destinationOnnx ((Get-FileHash -LiteralPath $directOnnx -Algorithm SHA256).Hash.ToLowerInvariant()) "DirectML ONNX Runtime installed from staged source"
    Assert-FileHash $destinationProvider ((Get-FileHash -LiteralPath $baseProvider -Algorithm SHA256).Hash.ToLowerInvariant()) "version-matched base provider installed"
    Assert-FileHash $destinationDirectMl ((Get-FileHash -LiteralPath $sourceDll -Algorithm SHA256).Hash.ToLowerInvariant()) "DirectML dependency installed from staged source"
    Assert-FileHash $unrelated $seededUnrelatedHash "unrelated destination file preserved"

    Write-Bytes -Path $destinationDirectMl -Bytes ([byte[]](99))
    Write-Bytes -Path $destinationProvider -Bytes ([byte[]](98))
    Write-Bytes -Path $destinationOnnx -Bytes ([byte[]](97))
    Assert-Fails { Install-TransactionalRuntimeFiles -FileEntries $entries -DestinationRoot $destinationRoot -TransactionRoot $transactionRoot -FailAfterCopies 2 } "Injected" "mid-install failure triggers rollback"
    Assert-FileHash $destinationDirectMl $seededDirectMlHash "rollback restores DirectML DLL"
    Assert-FileHash $destinationProvider $seededProviderHash "rollback restores provider DLL"
    Assert-FileHash $destinationOnnx $seededOnnxHash "rollback restores ONNX Runtime DLL"
    if ((Test-Path -LiteralPath $transactionRoot) -and @(Get-ChildItem -LiteralPath $transactionRoot -Force).Count -ne 0) {
        throw "transaction backups were retained after rollback"
    }

    $newDestination = Join-Path $testRoot "new-install"
    Assert-Fails { Install-TransactionalRuntimeFiles -FileEntries $entries -DestinationRoot $newDestination -TransactionRoot $transactionRoot -FailAfterCopies 1 } "Injected" "new destination failure rejected"
    foreach ($entry in $entries) {
        if (Test-Path -LiteralPath (Join-Path $newDestination $entry.RelativePath) -PathType Leaf) {
            throw "new destination retained a partial runtime file: $($entry.RelativePath)"
        }
    }
    Write-Host "PASS: new destination failure leaves no partial runtime files"

    $treeStage = Join-Path $testRoot "exact-tree-stage"
    Write-Bytes -Path (Join-Path $treeStage "lib/onnxruntime.dll") -Bytes ([byte[]](21, 22, 23))
    Write-Bytes -Path (Join-Path $treeStage "include/onnxruntime_cxx_api.h") -Bytes ([byte[]](31, 32))
    $treeEntries = @(
        (New-RuntimeEntry -Source (Join-Path $treeStage "lib/onnxruntime.dll") -RelativePath "lib/onnxruntime.dll" -Description "CPU fixture"),
        (New-RuntimeEntry -Source (Join-Path $treeStage "include/onnxruntime_cxx_api.h") -RelativePath "include/onnxruntime_cxx_api.h" -Description "CPU header")
    )
    $exactDestination = Join-Path $testRoot "exact-installed"
    Write-Bytes -Path (Join-Path $exactDestination "lib/onnxruntime.dll") -Bytes ([byte[]](99, 88))
    Write-Bytes -Path (Join-Path $exactDestination "lib/DirectML.dll") -Bytes ([byte[]](77))
    [void](Install-TransactionalRuntimeTree -FileEntries $treeEntries -DestinationRoot $exactDestination)
    Assert-Equal (Get-TreeFingerprint $exactDestination) (Get-TreeFingerprint $treeStage) "CPU tree file set and hashes exactly replace a DirectML tree"
    Assert-Equal ([string](Test-Path -LiteralPath (Join-Path $exactDestination "lib/DirectML.dll"))) "False" "stale DirectML DLL removed"

    $beforeReuse = Get-TreeFingerprint -Root $exactDestination -IncludeTimes
    [void](Install-TransactionalRuntimeTree -FileEntries $treeEntries -DestinationRoot $exactDestination)
    Assert-Equal (Get-TreeFingerprint -Root $exactDestination -IncludeTimes) $beforeReuse "exact CPU tree reused without rewriting files"

    foreach ($step in @("Copy", "BackupRename", "FinalRename")) {
        $failureDestination = Join-Path $testRoot ("exact-failure-" + $step)
        Write-Bytes -Path (Join-Path $failureDestination "lib/onnxruntime.dll") -Bytes ([byte[]](90, 91))
        Write-Bytes -Path (Join-Path $failureDestination "lib/DirectML.dll") -Bytes ([byte[]](92))
        $beforeFailure = Get-TreeFingerprint -Root $failureDestination -IncludeTimes
        Assert-Fails {
            Install-TransactionalRuntimeTree -FileEntries $treeEntries -DestinationRoot $failureDestination -FailAfterStep $step
        } ("Injected runtime tree failure after " + $step) ("exact tree " + $step + " failure rejected")
        Assert-Equal (Get-TreeFingerprint -Root $failureDestination -IncludeTimes) $beforeFailure ("exact tree " + $step + " failure restores original bytes and write times")
        Assert-Equal ([string]@(Get-ChildItem -LiteralPath $testRoot -Directory -Force -Filter ".runtime-tree-*").Count) "0" ("exact tree " + $step + " leaves no stage or backup directories")
    }

    $missingTreeDestination = Join-Path $testRoot "exact-new-install"
    [void](Install-TransactionalRuntimeTree -FileEntries $treeEntries -DestinationRoot $missingTreeDestination)
    Assert-Equal (Get-TreeFingerprint $missingTreeDestination) (Get-TreeFingerprint $treeStage) "missing destination receives exact CPU tree"
    Assert-Equal ([string]@(Get-ChildItem -LiteralPath $testRoot -Directory -Force -Filter ".runtime-tree-*").Count) "0" "successful tree installs leave no stage or backup directories"

}
finally {
    if (Test-Path -LiteralPath $testRoot) { Remove-Item -LiteralPath $testRoot -Recurse -Force }
}
