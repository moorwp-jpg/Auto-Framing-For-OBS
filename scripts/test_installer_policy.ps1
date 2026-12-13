[CmdletBinding()]
param()

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "installer_policy.ps1")

$fixtureRoot = Join-Path ([IO.Path]::GetTempPath()) ("obs-auto-framing-installer-policy-" + [guid]::NewGuid())

function Write-FixtureFile([string]$Path, [string]$Value) {
    New-Item -ItemType Directory -Path (Split-Path -Parent $Path) -Force | Out-Null
    Set-Content -LiteralPath $Path -Value $Value -Encoding Ascii -NoNewline
}

function Assert-Equal($Actual, $Expected, [string]$Description) {
    if ($Actual -cne $Expected) { throw "$Description (actual '$Actual', expected '$Expected')." }
}

function Assert-Rejected([scriptblock]$Action, [string]$Message, [string]$Description) {
    try { & $Action | Out-Null }
    catch {
        if (-not $_.Exception.Message.Contains($Message, [StringComparison]::Ordinal)) {
            throw "$Description failed for the wrong reason. Expected '$Message', got '$($_.Exception.Message)'."
        }
        Write-Host "Rejected as expected: $Description"
        return
    }
    throw "Installer policy failed to reject: $Description"
}

function New-ObsFixture([string]$Name) {
    $root = Join-Path $fixtureRoot $Name
    Write-FixtureFile (Join-Path $root "bin\64bit\obs64.exe") "fixture"
    return $root
}

function Copy-PolicyPayload([object[]]$Policy, [string]$Staging, [string]$ObsRoot) {
    foreach ($item in $Policy) {
        $target = Resolve-InstallerTargetPath -ObsRoot $ObsRoot -RelativePath $item.RelativePath
        New-Item -ItemType Directory -Path (Split-Path -Parent $target) -Force | Out-Null
        Copy-Item -LiteralPath (Join-Path $Staging $item.StagingPath) -Destination $target -Force
    }
}

function Get-FixtureHashes([string]$Root) {
    (Get-ChildItem -LiteralPath $Root -Recurse -File | Sort-Object FullName | Get-FileHash |
        ForEach-Object { "$($_.Path)=$($_.Hash)" }) -join "|"
}

function Copy-Manifest($Manifest) {
    $Manifest | ConvertTo-Json -Depth 6 | ConvertFrom-Json
}

$expectedReleaseHashes = @"
plugin 0.1.1 5a33fa827465a666559a5e01d58d7d885a964f069ef104a7bfbec5e468d30d51
plugin 0.2.0 959cafa1b2f8a819b3196040bf469cd6fdcb0385ff782823b3fa0073f0cdb4a0
runtime 0.1.1 c707fd4b555781b0d7ac6f6d64f2e94227793f9d21283664638c21817fe5597d
runtime 0.2.0 c707fd4b555781b0d7ac6f6d64f2e94227793f9d21283664638c21817fe5597d
effect 0.1.1 91db6e6c7776cba0a8322f09d3d7798669c27e3f9116a055c95fee9f4e6ec3ff
effect 0.2.0 88d393a6030e61341d2dfe3d5354884aacc95582b0f2ed35964f2bdc50b7665c
locale 0.1.1 cda8431ceebb74da1e854522226c5854ace7d400fe1baef2113583b5b4279a70
locale 0.2.0 48730d3ee539ecf2bf025c528012a18f767675c6d6ea328f4bcaccc01afad249
model 0.1.1 427cc366d34e27ff7a03e2899b5e3671425c262ea2291f88bb942bc1cc70b0f7
model 0.2.0 427cc366d34e27ff7a03e2899b5e3671425c262ea2291f88bb942bc1cc70b0f7
install-doc 0.2.0 f600f9ab0a102a0de563c37d9335a94b2e09343ac087a0e3e25089075742324c
troubleshooting-doc 0.2.0 e6b54a967cc876aba05ab96bb8e8eaa7616f2fde09709cea1eba5f0de631a1ec
license 0.2.0 8de210aebcbc549220dbe70e5acbeeb6f5103629fc92bfad4d8bcad5af99bb12
readme 0.2.0 aba9804467f0f56977132761af2bb5494abb177a6e9314a8f428f33df4db529a
security 0.2.0 482294b28f9138578cde8db9b2b41fa3a45dc0b2193e8241a5f38a2e1118ddfc
notices 0.2.0 db1ab6dd0c7925a95af2bb87b32f1d43aec640589511b844abfc3a5ef95ac8ba
"@
$expectedAssets = @"
obs-auto-framing-v0.1.1-windows-x64.zip 8cff523c196b48c38b77847e9e9721e926eeea94b4956b95eedacab73dc38f19
obs-auto-framing-v0.2.0-windows-x64.zip 4e8ffca2d0d0434cc1a59a78ed4d02f9b49342e257c22579a1350a7be671c5ce
obs-auto-framing-v0.2.0-windows-x64-installer.exe 1ce0d9ba0f4454466da69331f76755201ad4789e23a46b434930df4bf8d66fbc
"@

try {
    $descriptor = [ordered]@{
        cpu = @(Get-InstallerPayloadDescriptor -Edition cpu)
        directml = @(Get-InstallerPayloadDescriptor -Edition directml)
    }
    $cpuIds = "plugin,runtime,effect,locale,model,install-doc,troubleshooting-doc,license,readme,security,notices,onnxruntime-license,onnxruntime-notices"
    $dmlIds = "$cpuIds,directml-runtime,onnxruntime-providers-shared,directml-license,directml-license-code,directml-notices"
    Assert-Equal ($descriptor.cpu.id -join ",") $cpuIds "CPU payload order"
    Assert-Equal ($descriptor.directml.id -join ",") $dmlIds "DirectML payload order"
    Assert-Equal $descriptor.cpu.Count 13 "CPU count"
    Assert-Equal $descriptor.directml.Count 18 "DirectML count"
    $actualReleaseHashes = @(foreach ($item in $descriptor.directml) {
        foreach ($hash in $item.releaseHashes) { "$($item.id) $($hash.version) $($hash.sha256)" }
    })
    Assert-Equal ($actualReleaseHashes -join "|") (($expectedReleaseHashes -split '\r?\n') -join "|") "Pinned manual layout hashes"
    $pins = Get-PreviousInstallerAssets
    $actualPins = ($pins.Keys | ForEach-Object { "$_ $($pins[$_])" }) -join "|"
    Assert-Equal $actualPins (($expectedAssets -split '\r?\n') -join "|") "Published asset pins"

    $badPolicies = @(
        @{ Name = "wrong schema"; Change = { param($m) $m.schemaVersion = 1 }; Message = "Unsupported installer payload policy schema" }
        @{ Name = "unknown edition"; Change = { param($m) $m.payload[0].editions[0] = "other" }; Message = "Invalid payload edition" }
        @{ Name = "duplicate ID"; Change = { param($m) $m.payload[1].id = $m.payload[0].id }; Message = "IDs must be nonempty and unique" }
        @{ Name = "duplicate path"; Change = { param($m) $m.payload[1].relativePath = $m.payload[0].relativePath }; Message = "paths must be unique" }
        @{ Name = "bad hash"; Change = { param($m) $m.payload[0].releaseHashes[0].sha256 = "no" }; Message = "Invalid recognized manual-upgrade hash" }
        @{ Name = "missing v0.2.0 state hash"; Change = { param($m) $m.payload[0].releaseHashes = @($m.payload[0].releaseHashes[0]) }; Message = "Missing v0.2.0 installer-state hash" }
    )
    $documentPath = Get-InstallerPolicyPath
    $badPolicyPath = Join-Path $fixtureRoot "policy.json"
    foreach ($case in $badPolicies) {
        $doc = Get-Content -Raw -LiteralPath $documentPath | ConvertFrom-Json -AsHashtable
        & $case.Change $doc
        Write-FixtureFile $badPolicyPath ($doc | ConvertTo-Json -Depth 10)
        Assert-Rejected { Get-InstallerPayloadDescriptor -PolicyPath $badPolicyPath } $case.Message $case.Name
    }

    $stage = [ordered]@{}
    $policies = [ordered]@{}
    foreach ($edition in "cpu", "directml") {
        $stage[$edition] = Join-Path $fixtureRoot "stage-$edition"
        foreach ($item in $descriptor[$edition]) {
            $content = if ($item.id -in @("runtime", "plugin")) { "$edition $($item.id)" } else { $item.id }
            Write-FixtureFile (Join-Path $stage[$edition] $item.stagingPath) $content
        }
        Assert-InstallerStaging -StagingRoot $stage[$edition] -Edition $edition
        $policies[$edition] = @(Get-ResolvedInstallerPayloadPolicy -StagingRoot $stage[$edition] -Edition $edition)
        $missing = Join-Path $stage[$edition] "README.md"
        Remove-Item -LiteralPath $missing
        Assert-Rejected { Assert-InstallerStaging -StagingRoot $stage[$edition] -Edition $edition } "missing required file: README.md" "missing $edition file"
        Write-FixtureFile $missing "readme"
    }
    foreach ($case in @(
        @{ Path = "extra.txt"; Message = "unexpected files" },
        @{ Path = "build.pdb"; Message = "source, archive, or build files are forbidden" },
        @{ Path = ("pri" + "vate.txt"); Message = "notice names are forbidden" },
        @{ Path = "obs-plugins\64bit\DirectML.dll"; Message = "unexpected files" }
    )) {
        $path = Join-Path $stage.cpu $case.Path
        Write-FixtureFile $path "extra"
        Assert-Rejected { Assert-InstallerStaging -StagingRoot $stage.cpu } $case.Message "extra staging file $($case.Path)"
        Remove-Item -LiteralPath $path
    }
    $missing = Join-Path $stage.directml "obs-plugins\64bit\onnxruntime_providers_shared.dll"
    Remove-Item -LiteralPath $missing
    Assert-Rejected { Assert-InstallerStaging -StagingRoot $stage.directml -Edition directml } "missing required file: obs-plugins\64bit\onnxruntime_providers_shared.dll" "missing DirectML provider"
    Write-FixtureFile $missing "onnxruntime-providers-shared"
    Write-Host "Accepted both exact staging layouts."

    $states = @(Get-InstallerKnownStates -CpuPolicy $policies.cpu -DirectMLPolicy $policies.directml)
    $legacy, $cpu, $dml = $states
    Assert-Equal $legacy.Records.Count 11 "v0.2.0 state count"
    foreach ($record in $legacy.Records) {
        $pin = @($descriptor.cpu | Where-Object id -CEQ $record.Id)[0].releaseHashes | Where-Object version -CEQ "0.2.0"
        Assert-Equal $record.InstalledHash $pin.sha256 "v0.2.0 state hash"
    }
    foreach ($state in $cpu, $dml) {
        foreach ($record in $state.Records) {
            $expected = (Get-FileHash -LiteralPath (Join-Path $stage[$state.Edition] $record.StagingPath)).Hash.ToLowerInvariant()
            Assert-Equal $record.InstalledHash $expected "$($state.Edition) state hash"
        }
    }

    $root = New-ObsFixture "clean and switch"
    $manifests = @{}
    foreach ($state in $states) {
        $plan = @(Get-InstallerPreflightPlan -ObsRoot $root -States $states -Policy $state.Records)
        Assert-Equal @($plan | Where-Object Action -CEQ "InstallNew").Count $state.Records.Count "All clean files are new"
        Assert-Equal @($plan | Where-Object Copy).Count $state.Records.Count "All clean files are copied"
        $manifest = New-InstallerOwnershipManifest -ObsRoot $root -State $state -Plan $plan
        Assert-Equal (Test-InstallerOwnershipManifest -Manifest $manifest -States $states -ObsRoot $root).Valid $true "Valid state"
        $manifests[$state.Version + $state.Edition] = $manifest
    }
    $validCpu = $manifests["0.3.0cpu"]
    $validLegacy = $manifests["0.2.0"]
    $stateReason = "SchemaVersion, InstalledVersion or Edition does not match a supported installation"
    $badManifests = @(
        @{ Name = "unknown version"; Change = { param($m) $m.Metadata.InstalledVersion = "9.0.0" }; Reason = $stateReason }
        @{ Name = "schema/version mismatch"; Change = { param($m) $m.Metadata.SchemaVersion = "1" }; Reason = $stateReason }
        @{ Name = "missing edition"; Change = { param($m) $m.Metadata.PSObject.Properties.Remove("Edition") }; Reason = $stateReason }
        @{ Name = "unknown edition"; Change = { param($m) $m.Metadata.Edition = "other" }; Reason = $stateReason }
        @{ Name = "edition on schema 1"; Old = $true; Change = { param($m) $m.Metadata | Add-Member -NotePropertyName Edition -NotePropertyValue "cpu" }; Reason = $stateReason }
        @{ Name = "incomplete"; Change = { param($m) $m.Metadata.Complete = "false" }; Reason = "Complete is missing or is not exactly true" }
        @{ Name = "different root"; Change = { param($m) $m.Metadata.ObsRoot += "-other" }; Reason = "recorded OBS root differs from the uninstall root" }
        @{ Name = "wrong count"; Change = { param($m) $m.Metadata.FileCount = "99" }; Reason = "FileCount does not match the compiled payload count" }
        @{ Name = "swapped ID"; Change = { param($m) $m.Files[0].Id = $m.Files[1].Id }; Reason = "File.0 has a missing, swapped, or unexpected payload ID" }
        @{ Name = "changed path"; Change = { param($m) $m.Files[0].RelativePath = "bin\64bit\obs64.exe" }; Reason = "File.0 path differs from the compiled allowlist" }
        @{ Name = "changed version"; Change = { param($m) $m.Files[0].InstalledVersion = "0.2.0" }; Reason = "File.0 installed version is invalid" }
        @{ Name = "changed hash"; Change = { param($m) $m.Files[0].InstalledSHA256 = "other" }; Reason = "File.0 hash differs from the compiled payload hash" }
        @{ Name = "invalid Boolean"; Change = { param($m) $m.Files[0].CreatedByInstaller = "True" }; Reason = "File.0 CreatedByInstaller is not a valid Boolean" }
        @{ Name = "changed shared"; Change = { param($m) $m.Files[0].Shared = "true" }; Reason = "File.0 shared classification differs from compiled policy" }
        @{ Name = "changed removal"; Change = { param($m) $m.Files[0].RemoveOnUninstall = "false" }; Reason = "File.0 removal classification differs from compiled policy" }
        @{ Name = "malformed original hash"; Change = { param($m) $m.Files[0].OriginalSHA256 = "no" }; Reason = "File.0 OriginalSHA256 is malformed" }
    )
    foreach ($case in $badManifests) {
        $bad = if ($case.Old) { Copy-Manifest $validLegacy } else { Copy-Manifest $validCpu }
        & $case.Change $bad
        $validation = Test-InstallerOwnershipManifest -Manifest $bad -States $states -ObsRoot $root
        Assert-Equal $validation.Valid $false $case.Name
        Assert-Equal $validation.Reason $case.Reason $case.Name
        Write-Host "Rejected as expected: $($case.Name)"
    }

    Copy-PolicyPayload $cpu.Records $stage.cpu $root
    $repair = @(Get-InstallerPreflightPlan -ObsRoot $root -Policy $cpu.Records -States $states -ExistingManifest $validCpu)
    Assert-Equal @($repair | Where-Object Copy).Count 0 "Repair copies no unchanged files"
    $switch = @(Get-InstallerPreflightPlan -ObsRoot $root -Policy $dml.Records -States $states -ExistingManifest $validCpu)
    Assert-Equal @($switch | Where-Object Action -CEQ "CarryPriorInstallerOwnership").Count 13 "CPU to DirectML carried"
    Assert-Equal @($switch | Where-Object Action -CEQ "InstallNew").Count 5 "CPU to DirectML new"
    Copy-PolicyPayload $dml.Records $stage.directml $root
    $installedDml = New-InstallerOwnershipManifest -ObsRoot $root -State $dml -Plan $switch
    $switchBack = @(Get-InstallerPreflightPlan -ObsRoot $root -Policy $cpu.Records -States $states -ExistingManifest $installedDml)
    Assert-Equal @($switchBack | Where-Object Action -CEQ "CarryPriorInstallerOwnership").Count 13 "DirectML to CPU carried"
    $orphans = @(Get-InstallerOrphanPlan -ObsRoot $root -Policy $cpu.Records -States $states -Manifest $installedDml)
    Assert-Equal @($orphans | Where-Object Action -CEQ "RemoveOwned").Count 5 "Five removable DirectML orphans"
    $installedDml.Files[13].CreatedByInstaller = "false"
    Write-FixtureFile (Join-Path $root $installedDml.Files[14].RelativePath) "modified provider"
    $orphans = @(Get-InstallerOrphanPlan -ObsRoot $root -Policy $cpu.Records -States $states -Manifest $installedDml)
    Assert-Equal $orphans[0].Action "PreservePreExisting" "Unowned orphan preserved"
    Assert-Equal $orphans[1].Action "PreserveModified" "Modified orphan preserved"

    foreach ($state in $cpu, $dml) {
        $legacyRoot = New-ObsFixture "legacy to $($state.Edition)"
        $legacyFixture = @($legacy.Records | ForEach-Object {
            $source = Join-Path $legacyRoot $_.RelativePath
            Write-FixtureFile $source "previous installed $($_.Id)"
            $copy = $_.PSObject.Copy()
            $copy.InstalledHash = (Get-FileHash -LiteralPath $source).Hash.ToLowerInvariant()
            $copy
        })
        $legacyState = $legacy.PSObject.Copy()
        $legacyState.Records = $legacyFixture
        $owners = @($legacyFixture | ForEach-Object { @{ CreatedByInstaller = $true; ExistedBefore = $false; OriginalSHA256 = "" } })
        $oldManifest = New-InstallerOwnershipManifest -ObsRoot $legacyRoot -State $legacyState -Plan $owners
        $plan = @(Get-InstallerPreflightPlan -ObsRoot $legacyRoot -States @($legacyState, $cpu, $dml) -Policy $state.Records -ExistingManifest $oldManifest)
        Assert-Equal @($plan | Where-Object Action -CEQ "CarryPriorInstallerOwnership").Count 11 "Legacy payload carried"
        Assert-Equal @($plan | Where-Object Action -CEQ "InstallNew").Count ($state.Records.Count - 11) "Legacy installer gains selected files"
        foreach ($version in "0.1.1", "0.2.0") {
            $manualRoot = New-ObsFixture "manual $version to $($state.Edition)"
            $publishedItems = @($descriptor.cpu | Where-Object { $version -cin $_.releaseHashes.version })
            $expectedItems = @($publishedItems | Where-Object { $_.stagingPath -ceq $_.relativePath })
            foreach ($item in $publishedItems | Where-Object { $_.stagingPath -cne $_.relativePath }) {
                Write-FixtureFile (Join-Path $manualRoot $item.stagingPath) "manual $version $($item.id)"
            }
            $fixturePolicy = @(foreach ($item in $state.Records) {
                $copy = $item.PSObject.Copy()
                if ($item.Id -cin $expectedItems.id) {
                    $file = Join-Path $manualRoot $item.RelativePath
                    Write-FixtureFile $file "manual $version $($item.Id)"
                    $copy.PreviousHashes = @((Get-FileHash -LiteralPath $file).Hash.ToLowerInvariant())
                }
                $copy
            })
            $manual = @(Get-InstallerPreflightPlan -ObsRoot $manualRoot -States $states -Policy $fixturePolicy)
            Assert-Equal @($manual | Where-Object Action -CEQ "UpgradeRecognizedManual").Count $expectedItems.Count "Recognized v$version manual entries"
            Assert-Equal ($manual | Where-Object Id -CEQ "runtime").CreatedByInstaller $false "Pre-existing shared runtime remains unowned"
        }
    }

    $before = Get-FixtureHashes $root
    Assert-Rejected { Get-InstallerPreflightPlan -ObsRoot $root -States $states -Policy $dml.Records -ExistingManifest $installedDml } "was modified; no files may be changed" "modified installer-owned file"
    Assert-Equal (Get-FixtureHashes $root) $before "Rejected plan leaves all files unchanged"
    $unknown = New-ObsFixture "unknown"
    Write-FixtureFile (Join-Path $unknown $cpu.Records[0].RelativePath) "unknown"
    Assert-Rejected { Get-InstallerPreflightPlan -ObsRoot $unknown -States $states -Policy $cpu.Records } "Unknown or modified payload" "unknown file"
    $manualDml = New-ObsFixture "DirectML zip to CPU"
    Copy-PolicyPayload $dml.Records $stage.directml $manualDml
    Assert-Rejected { Get-InstallerPreflightPlan -ObsRoot $manualDml -States $states -Policy $cpu.Records } "Unknown or modified payload" "DirectML zip layout to CPU"

    foreach ($state in $cpu, $dml) {
        $uninstallRoot = New-ObsFixture "uninstall $($state.Edition)"
        Copy-PolicyPayload $state.Records $stage[$state.Edition] $uninstallRoot
        $manifest = Copy-Manifest $manifests[$state.Version + $state.Edition]
        $manifest.Metadata.ObsRoot = $uninstallRoot
        $manifest.Files[1].CreatedByInstaller = "false"
        Write-FixtureFile (Join-Path $uninstallRoot $manifest.Files[2].RelativePath) "changed"
        Remove-Item -LiteralPath (Join-Path $uninstallRoot $manifest.Files[3].RelativePath)
        $plan = @(Get-InstallerUninstallPlan -ObsRoot $uninstallRoot -States $states -Manifest $manifest)
        Assert-Equal ($plan[0..3].Action -join ",") "RemoveOwned,PreservePreExisting,PreserveModified,Absent" "Uninstall outcomes"
    }
    Assert-Equal (Get-InstallerUninstallPlan -ObsRoot $root -States $states -Manifest $validLegacy).Action "PreserveInvalidManifest" "New uninstaller preserves a legacy manifest"

    foreach ($name in $pins.Keys) {
        Assert-PreviousInstallerAssetIdentity -Name $name -SHA256 $pins[$name] -Pins $pins
        Assert-Rejected { Assert-PreviousInstallerAssetIdentity -Name "wrong-$name" -SHA256 $pins[$name] -Pins $pins } "Unexpected public asset name" "wrong name for $name"
        Assert-Rejected { Assert-PreviousInstallerAssetIdentity -Name $name -SHA256 ("0" * 64) -Pins $pins } "Public asset SHA-256 mismatch" "wrong hash for $name"
    }

    $versionCases = [ordered]@{
        "6.7.2" = $false
        "6.7.3" = $true
        "6.7.4" = $true
        "6.8.0" = $true
        "7.0.0" = $true
        "6.7.3.0" = $true
        "Inno Setup 6.7.3 (u)" = $true
    }
    foreach ($versionText in $versionCases.Keys) {
        $parsedVersion = ConvertTo-InnoSetupVersion -VersionText $versionText
        Assert-Equal (Test-InnoSetupMinimumVersion -Detected $parsedVersion) `
            $versionCases[$versionText] "Incorrect Inno Setup minimum result for $versionText"
    }
    foreach ($invalidVersion in @("", "invalid", "6", "6.7")) {
        Assert-Rejected {
            ConvertTo-InnoSetupVersion -VersionText $invalidVersion
        } "Inno Setup" "indeterminate Inno Setup version '$invalidVersion'"
    }
    $indeterminateCompiler = Join-Path $fixtureRoot "ISCC.exe"
    Write-FixtureFile -Path $indeterminateCompiler -Value "not an Inno Setup compiler"
    Assert-Rejected {
        Get-InnoSetupVersion -CompilerPath $indeterminateCompiler
    } "does not identify itself" "compiler with indeterminate FileVersionInfo"

    $buildInstallerText = Get-Content -Raw -LiteralPath (
        Join-Path $PSScriptRoot "build_installer.ps1")
    $versionCheckIndex = $buildInstallerText.IndexOf(
        '$detectedInnoVersion = Get-InnoSetupVersion')
    $minimumCheckIndex = $buildInstallerText.IndexOf(
        'Test-InnoSetupMinimumVersion -Detected')
    $compilerInvocationIndex = $buildInstallerText.IndexOf('& $iscc @isccArguments')
    if ($versionCheckIndex -lt 0 -or $minimumCheckIndex -lt 0 -or
        $compilerInvocationIndex -lt 0 -or
        $versionCheckIndex -gt $compilerInvocationIndex -or
        $minimumCheckIndex -gt $compilerInvocationIndex) {
        throw "Inno Setup version validation must occur before compiler invocation."
    }
    Write-Host "Validated Inno Setup 6.7.3 minimum-version parsing and comparison."

    foreach ($allowedRoot in @(
        @{ Path = "C:\Program Files\obs-studio"; Drive = [System.IO.DriveType]::Fixed },
        @{ Path = "C:\Local OBS With Spaces"; Drive = [System.IO.DriveType]::Fixed },
        @{ Path = "E:\Portable OBS"; Drive = [System.IO.DriveType]::Removable }
    )) {
        if (-not (Test-InstallerRootLocationPolicy -ObsRoot $allowedRoot.Path `
                -DriveType $allowedRoot.Drive)) {
            throw "Local installer root policy rejected '$($allowedRoot.Path)'."
        }
    }
    foreach ($rejectedRoot in @(
        @{ Path = "\\server\share\obs-studio"; Drive = [System.IO.DriveType]::Network },
        @{ Path = "\\server\share\obs-studio\bin\64bit\obs64.exe"; Drive = [System.IO.DriveType]::Fixed },
        @{ Path = "Z:\mapped-obs"; Drive = [System.IO.DriveType]::Network },
        @{ Path = "relative\obs-studio"; Drive = [System.IO.DriveType]::Fixed },
        @{ Path = "::invalid::"; Drive = [System.IO.DriveType]::Fixed }
    )) {
        if (Test-InstallerRootLocationPolicy -ObsRoot $rejectedRoot.Path `
                -DriveType $rejectedRoot.Drive) {
            throw "Network, relative, or malformed installer root was accepted: $($rejectedRoot.Path)"
        }
    }

    $invalidObsRoot = Join-Path $fixtureRoot "invalid-obs"
    New-Item -ItemType Directory -Path $invalidObsRoot -Force | Out-Null
    if (Test-ObsInstallationRoot -ObsRoot $invalidObsRoot) {
        throw "Invalid OBS root was accepted."
    }
    $obsRoot = Join-Path $fixtureRoot "custom obs root"
    $null = New-ObsFixture "custom obs root"
    if (-not (Test-ObsInstallationRoot -ObsRoot $obsRoot)) {
        throw "Valid custom OBS root was rejected."
    }
    $portableRoot = Join-Path $fixtureRoot "local portable obs root"
    $null = New-ObsFixture "local portable obs root"
    if (-not (Test-ObsInstallationRoot -ObsRoot $portableRoot)) {
        throw "Valid local portable OBS root was rejected."
    }
    Write-Host "Validated local fixed, custom, portable, UNC, and mapped-drive root policy."

    $installerScriptText = Get-Content -Raw -LiteralPath (
        Join-Path (Join-Path $PSScriptRoot "..") "installer\obs-auto-framing.iss")
    foreach ($directive in @(
        "RedirectionGuard=yes", "AllowUNCPath=no", "AllowNetworkDrive=no",
        "PrivilegesRequired=admin", "PrivilegesRequiredOverridesAllowed=commandline", "CloseApplications=no",
        "SetupMutex=OBS-Auto-Framing-Public-Installer-{#StableAppId}",
        'UninstallFilesDir={app}\data\obs-plugins\{#PluginName}\installer'
    )) {
        if ($installerScriptText -cnotmatch [regex]::Escape($directive)) {
            throw "Installer script is missing required security directive: $directive"
        }
    }
    foreach ($requiredText in @(
        "ObsRootLocationIsLocal", "WindowsGetDriveType", "UNC paths and mapped network drives"
    )) {
        if ($installerScriptText -cnotmatch [regex]::Escape($requiredText)) {
            throw "Installer script is missing local-root enforcement: $requiredText"
        }
    }
    $dirsBlock = @(
        "[Dirs]"
        'Name: "{app}\data\obs-plugins\{#PluginName}"; Flags: uninsalwaysuninstall'
        'Name: "{app}\data\obs-plugins\{#PluginName}\installer"; Flags: uninsalwaysuninstall'
    ) -join "`n"
    if (-not ($installerScriptText -replace "`r`n", "`n").Contains("`n$dirsBlock`n")) {
        throw "Installer script must record the plugin data and installer folders for removal when they are empty."
    }

    foreach ($injectedPath in @(
        "..\outside.dll", "data\..\outside.dll", "C:\outside.dll",
        "\\server\share\outside.dll", "/outside.dll"
    )) {
        Assert-Rejected {
            Resolve-InstallerTargetPath -ObsRoot $obsRoot -RelativePath $injectedPath
        } "Installer path" "unsafe path $injectedPath"
    }

    $runtimeSource = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot "test_installer_runtime.ps1")
    $beforeWork = $runtimeSource.IndexOf('Assert-PreviousInstallerAsset -Path')
    $createWork = $runtimeSource.IndexOf('New-Item -ItemType Directory -Path $workPath')
    if ($beforeWork -lt 0 -or $createWork -le $beforeWork) {
        throw "Runtime must validate public assets before creating the work directory."
    }

    Write-Host "Installer policy tests passed."
}
finally {
    $tempPrefix = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\','/') + [IO.Path]::DirectorySeparatorChar
    $resolved = [IO.Path]::GetFullPath($fixtureRoot)
    if (-not $resolved.StartsWith($tempPrefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Installer fixture cleanup escaped the temporary directory."
    }
    if (Test-Path -LiteralPath $resolved) { Remove-Item -LiteralPath $resolved -Recurse -Force }
}
