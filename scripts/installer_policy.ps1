[CmdletBinding()]
param()

$ErrorActionPreference = "Stop"

function Get-InstallerPolicyPath {
    return [System.IO.Path]::GetFullPath(
        (Join-Path (Join-Path $PSScriptRoot "..") "installer\payload-policy.json"))
}

function ConvertTo-InnoSetupVersion {
    param([string]$VersionText)

    if ([string]::IsNullOrWhiteSpace($VersionText)) {
        throw "The Inno Setup compiler version is empty."
    }
    $match = [regex]::Match(
        $VersionText, '(?<!\d)(?<major>\d+)\.(?<minor>\d+)\.(?<patch>\d+)(?:\.(?<build>\d+))?')
    if (-not $match.Success) {
        throw "Could not parse an Inno Setup major, minor, and patch version from '$VersionText'."
    }
    $normalized = "$($match.Groups['major'].Value).$($match.Groups['minor'].Value)." +
        $match.Groups['patch'].Value
    if ($match.Groups['build'].Success) {
        $normalized += ".$($match.Groups['build'].Value)"
    }
    try {
        return [version]$normalized
    }
    catch {
        throw "Could not parse the Inno Setup compiler version '$VersionText'."
    }
}

function Test-InnoSetupMinimumVersion {
    param(
        [Parameter(Mandatory = $true)][version]$Detected,
        [version]$Minimum = [version]"6.7.3"
    )

    return $Detected -ge $Minimum
}

function Get-InnoSetupVersion {
    param([Parameter(Mandatory = $true)][string]$CompilerPath)

    if (-not (Test-Path -LiteralPath $CompilerPath -PathType Leaf)) {
        throw "Inno Setup compiler not found: $CompilerPath"
    }
    $compilerInfo = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($CompilerPath)
    $compilerProductName = ([string]$compilerInfo.ProductName).Trim()
    $compilerDescription = ([string]$compilerInfo.FileDescription).Trim()
    if ($compilerProductName -cne "Inno Setup" -or
        $compilerDescription -cne "Inno Setup Command-Line Compiler") {
        throw "The resolved compiler does not identify itself as Inno Setup ISCC.exe: $CompilerPath"
    }
    $versionSources = @(
        [pscustomobject]@{ Text = $compilerInfo.ProductVersion; Source = $CompilerPath },
        [pscustomobject]@{ Text = $compilerInfo.FileVersion; Source = $CompilerPath }
    )

    # Official installed builds may stamp ISCC.exe as 0.0.0.0. In that case,
    # the Inno-generated uninstaller beside the compiler carries the package ProductVersion.
    $packageMetadataPath = Join-Path (Split-Path -Parent $CompilerPath) "unins000.exe"
    if (Test-Path -LiteralPath $packageMetadataPath -PathType Leaf) {
        $packageInfo = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($packageMetadataPath)
        if (([string]$packageInfo.ProductName).Trim() -ceq "Inno Setup") {
            $versionSources += @(
                [pscustomobject]@{ Text = $packageInfo.ProductVersion; Source = $packageMetadataPath },
                [pscustomobject]@{ Text = $packageInfo.FileVersion; Source = $packageMetadataPath }
            )
        }
    }

    foreach ($candidate in $versionSources) {
        if ([string]::IsNullOrWhiteSpace([string]$candidate.Text)) {
            continue
        }
        try {
            $parsed = ConvertTo-InnoSetupVersion -VersionText ([string]$candidate.Text)
            if ($parsed.Major -ne 0 -or $parsed.Minor -ne 0 -or
                $parsed.Build -ne 0 -or $parsed.Revision -gt 0) {
                return $parsed
            }
        }
        catch {
            continue
        }
    }
    throw "Could not determine a nonzero Inno Setup compiler version from FileVersionInfo: $CompilerPath"
}

function Get-PreviousInstallerReleases {
    # The published releases that setup recognizes, in policy order. v0.1.1 had no installer.
    @(
        @{ Version = "0.1.1"; Suffix = ""; Edition = "cpu" }
        @{ Version = "0.2.0"; Suffix = ""; Edition = "cpu"; SchemaVersion = 1; PayloadCount = 11 }
        @{ Version = "0.3.0"; Suffix = ""; Edition = "cpu"; SchemaVersion = 2; PayloadCount = 13 }
        @{ Version = "0.3.0"; Suffix = "-directml"; Edition = "directml"; SchemaVersion = 2; PayloadCount = 18 }
    )
}

function Get-InstallerReleaseHash {
    param($Item, [string]$Version, [string]$Edition)

    # A release hash without an edition applies to every edition that ships the file.
    $entries = @($Item.releaseHashes | Where-Object {
        $_.version -ceq $Version -and ($null -eq $_.edition -or $_.edition -ceq $Edition)
    })
    if ($entries.Count -ne 1) { throw "Missing v$Version $Edition installer-state hash for '$($Item.id)'." }
    return $entries[0].sha256
}

function Read-InstallerPolicy {
    param([string]$PolicyPath = (Get-InstallerPolicyPath))

    $document = Get-Content -Raw -LiteralPath $PolicyPath | ConvertFrom-Json -AsHashtable
    if ($document.schemaVersion -cne 2) {
        throw "Unsupported installer payload policy schema: $($document.schemaVersion)"
    }
    $counts = @{ cpu = 13; directml = 18 }
    if ($document.editions.Count -ne $counts.Count -or $document.payload.Count -ne 18) {
        throw "Installer policy must declare two editions and 18 payload items."
    }
    foreach ($edition in $counts.Keys) {
        if ($edition -cnotin $document.editions.Keys -or $document.editions[$edition].payloadCount -cne $counts[$edition]) {
            throw "Invalid payload count for edition '$edition'."
        }
    }

    $ids = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $paths = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $stagingPaths = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($item in $document.payload) {
        if ([string]::IsNullOrWhiteSpace($item.id) -or -not $ids.Add($item.id)) {
            throw "Installer payload IDs must be nonempty and unique: $($item.id)"
        }
        foreach ($name in "stagingPath", "relativePath") {
            $null = Resolve-InstallerTargetPath -ObsRoot ([IO.Path]::GetTempPath()) -RelativePath $item[$name]
        }
        if (-not $paths.Add($item.relativePath.Replace('/', '\')) -or
            -not $stagingPaths.Add($item.stagingPath.Replace('/', '\'))) {
            throw "Installer payload paths must be unique: $($item.id)"
        }
        if ($item.editions.Count -eq 0 -or @($item.editions | Where-Object { $_ -cnotin @("cpu", "directml") }).Count -or
            @($item.editions | Select-Object -Unique).Count -ne $item.editions.Count) {
            throw "Invalid payload edition for '$($item.id)'."
        }
        foreach ($name in "shared", "recognizedManualUpgrade", "removeOnUninstall") {
            if ($item[$name] -isnot [bool]) { throw "Invalid $name for '$($item.id)'." }
        }
        if ($item.releaseHashes -isnot [array]) { throw "Missing release hashes for '$($item.id)'." }
        $versions = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
        foreach ($entry in $item.releaseHashes) {
            $entryEditions = if ($null -eq $entry.edition) { $item.editions } else { @($entry.edition) }
            if ($entry.version -cnotin @("0.1.1", "0.2.0", "0.3.0") -or $entry.sha256 -cnotmatch '^[0-9a-f]{64}$' -or
                @($entryEditions | Where-Object {
                    $_ -cnotin $item.editions -or -not $versions.Add("$($entry.version) $_")
                }).Count) {
                throw "Invalid recognized manual-upgrade hash for '$($item.id)'."
            }
        }
    }
    foreach ($edition in $counts.Keys) {
        if (@($document.payload | Where-Object { $edition -cin $_.editions }).Count -ne $counts[$edition]) {
            throw "Installer payload count differs for edition '$edition'."
        }
    }
    $cpuIds = @($document.payload | Where-Object { "cpu" -cin $_.editions } | ForEach-Object id)
    $dmlIds = @($document.payload | Where-Object { "directml" -cin $_.editions } | ForEach-Object id)
    if (($cpuIds -join '|') -cne ($dmlIds[0..12] -join '|')) {
        throw "CPU payload must match the first 13 DirectML IDs."
    }
    $null = Get-PreviousInstallerAssets -Document $document
    $releases = Get-PreviousInstallerReleases
    for ($index = 0; $index -lt $releases.Count; $index++) {
        $release = $releases[$index]
        if (-not $release.PayloadCount) { continue }
        $state = $document.previousReleases[$index].installerState
        if ($state.schemaVersion -cne $release.SchemaVersion -or $state.edition -cne $release.Edition -or
            ($state.payloadIds -join '|') -cne ($dmlIds[0..($release.PayloadCount - 1)] -join '|')) {
            throw "Invalid v$($release.Version) $($release.Edition) installer state."
        }
        foreach ($id in $state.payloadIds) {
            $item = @($document.payload | Where-Object id -CEQ $id)[0]
            $null = Get-InstallerReleaseHash -Item $item -Version $release.Version -Edition $release.Edition
        }
    }
    return $document
}

function Get-PreviousInstallerAssets {
    param($Document = (Read-InstallerPolicy))

    $expected = Get-PreviousInstallerReleases
    if ($Document.previousReleases.Count -ne $expected.Count) {
        throw "Expected $($expected.Count) previous release packages."
    }
    $pins = [ordered]@{}
    for ($index = 0; $index -lt $expected.Count; $index++) {
        $version = $expected[$index].Version
        $release = $Document.previousReleases[$index]
        if ($release.version -cne $version) { throw "Missing or misplaced pins for v$version." }
        $stem = "obs-auto-framing-v$version-windows-x64$($expected[$index].Suffix)"
        if ($release.zipAsset -cne "$stem.zip" -or $release.zipSHA256 -cnotmatch '^[0-9a-f]{64}$') {
            throw "Invalid public ZIP pin for v$version."
        }
        $pins[$release.zipAsset] = $release.zipSHA256
        if ($expected[$index].PayloadCount) {
            if ($release.installerAsset -cne "$stem-installer.exe" -or $release.installerSHA256 -cnotmatch '^[0-9a-f]{64}$') {
                throw "Invalid public installer pin for v$version."
            }
            $pins[$release.installerAsset] = $release.installerSHA256
        }
    }
    return $pins
}

function Assert-PreviousInstallerAssetIdentity {
    param([string]$Name, [string]$SHA256, $Pins = (Get-PreviousInstallerAssets))

    if ($Name -cnotin $Pins.Keys) { throw "Unexpected public asset name: $Name" }
    if ($SHA256 -cne $Pins[$Name]) { throw "Public asset SHA-256 mismatch: $Name" }
}

function Assert-PreviousInstallerAsset {
    param([string]$Path, $Pins = (Get-PreviousInstallerAssets))

    $file = Get-Item -LiteralPath $Path
    $hash = (Get-FileHash -LiteralPath $file.FullName).Hash.ToLowerInvariant()
    Assert-PreviousInstallerAssetIdentity -Name $file.Name -SHA256 $hash -Pins $Pins
    return $hash
}

function Resolve-InstallerTargetPath {
    param(
        [Parameter(Mandatory = $true)][string]$ObsRoot,
        [Parameter(Mandatory = $true)][string]$RelativePath
    )

    if ([string]::IsNullOrWhiteSpace($RelativePath) -or
        [System.IO.Path]::IsPathRooted($RelativePath) -or
        $RelativePath.StartsWith('\') -or
        $RelativePath.StartsWith('/') -or
        $RelativePath.Contains(':')) {
        throw "Installer path must be a nonempty relative path: $RelativePath"
    }

    $segments = @($RelativePath.Replace('/', '\').Split('\'))
    if ($segments.Count -eq 0 -or
        @($segments | Where-Object {
            [string]::IsNullOrWhiteSpace($_) -or $_ -eq "." -or $_ -eq ".."
        }).Count -gt 0) {
        throw "Installer path contains invalid or traversing segments: $RelativePath"
    }

    $rootFull = [System.IO.Path]::GetFullPath($ObsRoot).TrimEnd('\', '/')
    $targetFull = [System.IO.Path]::GetFullPath((Join-Path $rootFull ($segments -join '\')))
    $rootPrefix = $rootFull + [System.IO.Path]::DirectorySeparatorChar
    if (-not $targetFull.StartsWith($rootPrefix, [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "Installer path escapes the OBS root: $RelativePath"
    }
    return $targetFull
}

function ConvertTo-InstallerRelativePath {
    param(
        [Parameter(Mandatory = $true)][string]$Root,
        [Parameter(Mandatory = $true)][string]$Path
    )

    $rootFull = [System.IO.Path]::GetFullPath($Root).TrimEnd('\', '/')
    $pathFull = [System.IO.Path]::GetFullPath($Path)
    $rootPrefix = $rootFull + [System.IO.Path]::DirectorySeparatorChar
    if (-not $pathFull.StartsWith($rootPrefix, [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "Path is outside the expected root: $Path"
    }
    return $pathFull.Substring($rootPrefix.Length).Replace('/', '\')
}

function Get-InstallerPayloadDescriptor {
    param(
        [ValidateSet("cpu", "directml")][string]$Edition = "cpu",
        [string]$PolicyPath = (Get-InstallerPolicyPath)
    )

    return (Read-InstallerPolicy -PolicyPath $PolicyPath).payload | Where-Object { $Edition -cin $_.editions }
}

function Get-ResolvedInstallerPayloadPolicy {
    param(
        [Parameter(Mandatory = $true)][string]$StagingRoot,
        [ValidateSet("cpu", "directml")][string]$Edition = "cpu"
    )

    $root = (Resolve-Path -LiteralPath $StagingRoot).Path
    foreach ($item in Get-InstallerPayloadDescriptor -Edition $Edition) {
        $source = Resolve-InstallerTargetPath -ObsRoot $root -RelativePath $item.stagingPath
        [pscustomobject]@{
            Id = $item.id
            StagingPath = $item.stagingPath
            RelativePath = $item.relativePath
            Shared = $item.shared
            RecognizedManualUpgrade = $item.recognizedManualUpgrade
            RemoveOnUninstall = $item.removeOnUninstall
            PreviousHashes = @($item.releaseHashes | Where-Object {
                $null -eq $_.edition -or $_.edition -ceq $Edition
            } | ForEach-Object sha256)
            InstalledHash = (Get-FileHash -LiteralPath $source).Hash.ToLowerInvariant()
        }
    }
}

function Get-InstallerKnownStates {
    param([object[]]$CpuPolicy, [object[]]$DirectMLPolicy)

    $document = Read-InstallerPolicy
    $previous = @(foreach ($release in $document.previousReleases | Where-Object { $_.installerState }) {
        $state = $release.installerState
        $records = @(foreach ($id in $state.payloadIds) {
            $item = @($document.payload | Where-Object id -CEQ $id)[0]
            [pscustomobject]@{
                Id = $item.id
                RelativePath = $item.relativePath
                InstalledHash = Get-InstallerReleaseHash -Item $item -Version $release.version -Edition $state.edition
                Shared = $item.shared
                RemoveOnUninstall = $item.removeOnUninstall
            }
        })
        [pscustomobject]@{
            SchemaVersion = [string]$state.schemaVersion; Version = $release.version
            Edition = $(if ($state.schemaVersion -ceq 1) { "" } else { $state.edition })
            Current = $false; Records = $records
        }
    })
    # The installer script relies on this order: v0.2.0, this version's two editions, then v0.3.0's two editions.
    $previous[0]
    [pscustomobject]@{ SchemaVersion = "2"; Version = "0.3.1"; Edition = "cpu"; Current = $true; Records = $CpuPolicy }
    [pscustomobject]@{ SchemaVersion = "2"; Version = "0.3.1"; Edition = "directml"; Current = $true; Records = $DirectMLPolicy }
    $previous[1..2]
}

function Test-InstallerRootLocationPolicy {
    param(
        [string]$ObsRoot,
        [System.IO.DriveType]$DriveType = [System.IO.DriveType]::Unknown
    )

    if ([string]::IsNullOrWhiteSpace($ObsRoot) -or
        -not [System.IO.Path]::IsPathRooted($ObsRoot) -or
        $ObsRoot.StartsWith("\\", [System.StringComparison]::Ordinal)) {
        return $false
    }
    try {
        $rootFull = [System.IO.Path]::GetFullPath($ObsRoot)
        $pathRoot = [System.IO.Path]::GetPathRoot($rootFull)
        if ([string]::IsNullOrWhiteSpace($pathRoot)) {
            return $false
        }
        if (-not $PSBoundParameters.ContainsKey("DriveType")) {
            $DriveType = ([System.IO.DriveInfo]::new($pathRoot)).DriveType
        }
    }
    catch {
        return $false
    }
    return $DriveType -eq [System.IO.DriveType]::Fixed -or
        $DriveType -eq [System.IO.DriveType]::Removable
}

function Test-ObsInstallationRoot {
    param([Parameter(Mandatory = $true)][string]$ObsRoot)
    if (-not (Test-InstallerRootLocationPolicy -ObsRoot $ObsRoot)) {
        return $false
    }
    $rootFull = [System.IO.Path]::GetFullPath($ObsRoot)
    return (Test-Path -LiteralPath (Join-Path $rootFull "bin\64bit\obs64.exe") -PathType Leaf)
}

function Assert-InstallerStaging {
    param(
        [Parameter(Mandatory = $true)][string]$StagingRoot,
        [ValidateSet("cpu", "directml")][string]$Edition = "cpu"
    )

    if (-not (Test-Path -LiteralPath $StagingRoot -PathType Container)) {
        throw "Installer staging directory not found: $StagingRoot"
    }
    $root = (Resolve-Path -LiteralPath $StagingRoot).Path
    $expected = @(Get-InstallerPayloadDescriptor -Edition $Edition | ForEach-Object stagingPath)
    foreach ($relativePath in $expected) {
        $resolved = Resolve-InstallerTargetPath -ObsRoot $root -RelativePath $relativePath
        if (-not (Test-Path -LiteralPath $resolved -PathType Leaf)) {
            throw "Installer policy failed; missing required file: $relativePath"
        }
    }

    $files = @(Get-ChildItem -LiteralPath $root -Recurse -File -Force)
    $relativeFiles = @($files | ForEach-Object {
        ConvertTo-InstallerRelativePath -Root $root -Path $_.FullName
    })
    $blockedExtensions = @(
        ".7z", ".bat", ".c", ".cc", ".cmake", ".cpp", ".cxx", ".exe", ".h", ".hpp",
        ".ilk", ".iobj", ".ipdb", ".iss", ".lib", ".obj", ".pdb", ".ps1", ".pt",
        ".py", ".sha256", ".tar", ".zip"
    )
    $blocked = @($files | Where-Object { $blockedExtensions -contains $_.Extension.ToLowerInvariant() })
    if ($blocked.Count -gt 0) {
        throw "Installer policy failed; source, archive, or build files are forbidden: " +
            (@($blocked | ForEach-Object {
                ConvertTo-InstallerRelativePath -Root $root -Path $_.FullName
            }) -join ', ')
    }

    $privateNamePattern = '(?i)(^|[\\/])(?:yolo26[^\\/]*|[^\\/]*pose[^\\/]*|private[^\\/]*)($|[\\/])'
    $privatePaths = @($relativeFiles | Where-Object { $_ -match $privateNamePattern })
    if ($privatePaths.Count -gt 0) {
        throw "Installer policy failed; private model, pose, or notice names are forbidden: $($privatePaths -join ', ')"
    }
    $unexpected = @($relativeFiles | Where-Object { $expected -notcontains $_ })
    if ($unexpected.Count -gt 0) {
        throw "Installer policy failed; unexpected files: $($unexpected -join ', ')"
    }

    $models = @(Get-ChildItem -LiteralPath (
        Join-Path $root "data\obs-plugins\obs-auto-framing\models") -File)
    if ($models.Count -ne 1 -or $models[0].Name -cne "yolox_tiny.onnx") {
        throw "Installer policy failed; the normal installer must contain only yolox_tiny.onnx."
    }
}

function Test-InstallerOwnershipManifest {
    param($Manifest, [object[]]$States, [string]$ObsRoot, [switch]$Uninstall)

    function Invalid([string]$Reason) {
        [pscustomobject]@{ Valid = $false; Reason = $Reason; State = $null; Records = @() }
    }

    if ($null -eq $Manifest) { return Invalid "ownership manifest is missing" }
    $metadata = $Manifest.Metadata
    $hasEdition = if ($metadata -is [Collections.IDictionary]) {
        "Edition" -iin $metadata.Keys
    }
    else { $null -ne $metadata.PSObject.Properties["Edition"] }
    $matches = @($States | Where-Object {
        $_.SchemaVersion -ceq $metadata.SchemaVersion -and $_.Version -ceq $metadata.InstalledVersion -and
            ($_.Current -or -not $Uninstall) -and
            (($_.SchemaVersion -ceq "1" -and -not $hasEdition) -or
                ($_.SchemaVersion -ceq "2" -and $hasEdition -and $_.Edition -ceq $metadata.Edition))
    })
    if ($matches.Count -ne 1) {
        return Invalid "SchemaVersion, InstalledVersion or Edition does not match a supported installation"
    }
    $state = $matches[0]
    if ($metadata.FileCount -cne [string]$state.Records.Count -or @($Manifest.Files).Count -ne $state.Records.Count) {
        return Invalid "FileCount does not match the compiled payload count"
    }
    if ($metadata.Complete -isnot [string] -or $metadata.Complete -cne "true") { return Invalid "Complete is missing or is not exactly true" }
    try {
        $rootMatches = [IO.Path]::GetFullPath($metadata.ObsRoot).TrimEnd('\','/') -ieq [IO.Path]::GetFullPath($ObsRoot).TrimEnd('\','/')
    }
    catch { $rootMatches = $false }
    if (-not $rootMatches) { return Invalid "recorded OBS root differs from the uninstall root" }

    for ($index = 0; $index -lt $state.Records.Count; $index++) {
        $record = $Manifest.Files[$index]
        $expected = $state.Records[$index]
        $section = "File.$index"
        if ($record.Id -cne $expected.Id) { return Invalid "$section has a missing, swapped, or unexpected payload ID" }
        if ($record.RelativePath -cne $expected.RelativePath) { return Invalid "$section path differs from the compiled allowlist" }
        if ($record.InstalledVersion -cne $state.Version) { return Invalid "$section installed version is invalid" }
        if ($record.InstalledSHA256 -cne $expected.InstalledHash) { return Invalid "$section hash differs from the compiled payload hash" }
        foreach ($field in "CreatedByInstaller", "ExistedBefore", "Shared", "RemoveOnUninstall") {
            if ($record.$field -isnot [string] -or $record.$field -cnotin @("true", "false")) { return Invalid "$section $field is not a valid Boolean" }
            if ($field -ceq "Shared" -and (($record.Shared -ceq "true") -ne $expected.Shared)) {
                return Invalid "$section shared classification differs from compiled policy"
            }
            if ($field -ceq "RemoveOnUninstall" -and (($record.RemoveOnUninstall -ceq "true") -ne $expected.RemoveOnUninstall)) {
                return Invalid "$section removal classification differs from compiled policy"
            }
        }
        if ($null -eq $record.OriginalSHA256 -or $record.OriginalSHA256 -cnotmatch '^(?:[0-9a-f]{64})?$') {
            return Invalid "$section OriginalSHA256 is malformed"
        }
    }
    [pscustomobject]@{ Valid = $true; Reason = ""; State = $state; Records = @($Manifest.Files) }
}

function Get-InstallerPreflightPlan {
    param([string]$ObsRoot, [object[]]$Policy, [object[]]$States, $ExistingManifest)

    $prior = @{}
    if ($null -ne $ExistingManifest) {
        $validated = Test-InstallerOwnershipManifest -Manifest $ExistingManifest -States $States -ObsRoot $ObsRoot
        if (-not $validated.Valid) {
            throw "Existing installer ownership manifest is incomplete or invalid. $($validated.Reason)"
        }
        foreach ($record in $validated.Records) { $prior[$record.Id] = $record }
    }

    foreach ($item in $Policy) {
        $target = Resolve-InstallerTargetPath -ObsRoot $ObsRoot -RelativePath $item.RelativePath
        $plan = [ordered]@{
            Id = $item.Id; Action = "InstallNew"; Copy = $true; CreatedByInstaller = $true
            ExistedBefore = $false; OriginalSHA256 = ""; TargetPath = $target
        }
        if (Test-Path -LiteralPath $target -PathType Leaf) {
            $currentHash = (Get-FileHash -LiteralPath $target).Hash.ToLowerInvariant()
            $record = $prior[$item.Id]
            if ($null -ne $record) {
                if ($currentHash -cne $record.InstalledSHA256) {
                    throw "Installer-owned payload '$($item.RelativePath)' was modified; no files may be changed."
                }
                $plan.Action = "CarryPriorInstallerOwnership"
                $plan.CreatedByInstaller = $record.CreatedByInstaller -ceq "true"
                $plan.ExistedBefore = $record.ExistedBefore -ceq "true"
                $plan.OriginalSHA256 = $record.OriginalSHA256
            }
            elseif ($item.RecognizedManualUpgrade -and
                ($currentHash -ceq $item.InstalledHash -or $currentHash -cin $item.PreviousHashes)) {
                $plan.Action = "UpgradeRecognizedManual"
                $plan.CreatedByInstaller = -not $item.Shared
                $plan.ExistedBefore = $true
                $plan.OriginalSHA256 = $currentHash
            }
            else {
                throw "Unknown or modified payload '$($item.RelativePath)' already exists; no files may be changed."
            }
            $plan.Copy = $currentHash -cne $item.InstalledHash
        }
        [pscustomobject]$plan
    }
}

function New-InstallerOwnershipManifest {
    param([string]$ObsRoot, $State, [object[]]$Plan, [bool]$Complete = $true)

    $metadata = [ordered]@{
        SchemaVersion = $State.SchemaVersion; InstalledVersion = $State.Version
        ObsRoot = [IO.Path]::GetFullPath($ObsRoot).TrimEnd('\','/')
        FileCount = [string]$State.Records.Count
        Complete = $Complete.ToString().ToLowerInvariant()
    }
    if ($State.SchemaVersion -ceq "2") { $metadata.Edition = $State.Edition }
    $files = for ($index = 0; $index -lt $State.Records.Count; $index++) {
        $item = $State.Records[$index]
        $owner = $Plan[$index]
        [pscustomobject]@{
            Id = $item.Id; RelativePath = $item.RelativePath; InstalledVersion = $State.Version
            InstalledSHA256 = $item.InstalledHash
            CreatedByInstaller = $owner.CreatedByInstaller.ToString().ToLowerInvariant()
            ExistedBefore = $owner.ExistedBefore.ToString().ToLowerInvariant()
            OriginalSHA256 = $owner.OriginalSHA256
            Shared = $item.Shared.ToString().ToLowerInvariant()
            RemoveOnUninstall = $item.RemoveOnUninstall.ToString().ToLowerInvariant()
        }
    }
    [pscustomobject]@{ Metadata = [pscustomobject]$metadata; Files = @($files) }
}

function Get-InstallerRemovalAction {
    param($Record, [string]$Path)

    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return "Absent" }
    if ((Get-FileHash -LiteralPath $Path).Hash.ToLowerInvariant() -cne $Record.InstalledSHA256) {
        return "PreserveModified"
    }
    if ($Record.CreatedByInstaller -cne "true" -or $Record.RemoveOnUninstall -cne "true") {
        return "PreservePreExisting"
    }
    return "RemoveOwned"
}

function Get-InstallerOrphanPlan {
    param([string]$ObsRoot, [object[]]$Policy, [object[]]$States, $Manifest)

    if ($null -eq $Manifest) { return }
    $validation = Test-InstallerOwnershipManifest -Manifest $Manifest -States $States -ObsRoot $ObsRoot
    if (-not $validation.Valid) { throw $validation.Reason }
    $newIds = @($Policy.Id)
    foreach ($record in $validation.Records) {
        if ($record.Id -cin $newIds) { continue }
        $target = Resolve-InstallerTargetPath -ObsRoot $ObsRoot -RelativePath $record.RelativePath
        $action = if ((Test-Path -LiteralPath $target -PathType Leaf) -and $record.CreatedByInstaller -cne "true") {
            "PreservePreExisting"
        }
        else { Get-InstallerRemovalAction $record $target }
        [pscustomobject]@{ Id = $record.Id; Action = $action; Path = $target }
    }
}

function Get-InstallerUninstallPlan {
    param([string]$ObsRoot, [object[]]$States, $Manifest)

    if (-not (Test-ObsInstallationRoot -ObsRoot $ObsRoot)) {
        return [pscustomobject]@{ Action = "PreserveInvalidRoot" }
    }
    $validation = Test-InstallerOwnershipManifest -Manifest $Manifest -States $States -ObsRoot $ObsRoot -Uninstall
    if (-not $validation.Valid) {
        return [pscustomobject]@{ Action = "PreserveInvalidManifest"; Reason = $validation.Reason }
    }

    foreach ($record in $validation.Records) {
        $target = Resolve-InstallerTargetPath -ObsRoot $ObsRoot -RelativePath $record.RelativePath
        $action = if ((Test-Path -LiteralPath $target -PathType Leaf) -and $record.CreatedByInstaller -cne "true") {
            "PreservePreExisting"
        }
        else { Get-InstallerRemovalAction $record $target }
        [pscustomobject]@{ Id = $record.Id; Action = $action; Path = $target }
    }
}

function Assert-ReleaseChecksum {
    param(
        [Parameter(Mandatory = $true)][string]$ArtifactPath,
        [Parameter(Mandatory = $true)][string]$ChecksumPath
    )
    if (-not (Test-Path -LiteralPath $ArtifactPath -PathType Leaf)) {
        throw "Release artifact not found: $ArtifactPath"
    }
    if (-not (Test-Path -LiteralPath $ChecksumPath -PathType Leaf)) {
        throw "Release checksum not found: $ChecksumPath"
    }
    $checksumText = (Get-Content -Raw -LiteralPath $ChecksumPath).Trim()
    $expectedName = [System.IO.Path]::GetFileName($ArtifactPath)
    if ($checksumText -notmatch '^([0-9a-fA-F]{64}) \*(.+)$' -or $Matches[2] -cne $expectedName) {
        throw "Invalid SHA-256 checksum file: $ChecksumPath"
    }
    if ((Get-FileHash -Algorithm SHA256 -LiteralPath $ArtifactPath).Hash -ine $Matches[1]) {
        throw "SHA-256 mismatch for $expectedName."
    }
}

function Assert-StagingMatchesZip {
    param(
        [Parameter(Mandatory = $true)][string]$StagingRoot,
        [Parameter(Mandatory = $true)][string]$ZipPath
    )
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $root = (Resolve-Path -LiteralPath $StagingRoot).Path
    $archive = [System.IO.Compression.ZipFile]::OpenRead($ZipPath)
    try {
        $entries = @($archive.Entries | Where-Object { -not [string]::IsNullOrEmpty($_.Name) })
        $entryNames = @($entries | ForEach-Object { $_.FullName.Replace('/', '\') })
        $stagedFiles = @(Get-ChildItem -LiteralPath $root -Recurse -File -Force)
        $stagedNames = @($stagedFiles | ForEach-Object {
            ConvertTo-InstallerRelativePath -Root $root -Path $_.FullName
        })
        if (@($entryNames | Where-Object { $stagedNames -notcontains $_ }).Count -gt 0 -or
            @($stagedNames | Where-Object { $entryNames -notcontains $_ }).Count -gt 0) {
            throw "Validated ZIP entries do not match installer staging."
        }
        foreach ($entry in $entries) {
            $stagedPath = Resolve-InstallerTargetPath -ObsRoot $root -RelativePath $entry.FullName
            $stream = $entry.Open()
            try {
                $sha = [System.Security.Cryptography.SHA256]::Create()
                try {
                    $entryHash = [System.BitConverter]::ToString(
                        $sha.ComputeHash($stream)).Replace("-", "")
                }
                finally { $sha.Dispose() }
            }
            finally { $stream.Dispose() }
            if ($entryHash -ine (Get-FileHash -Algorithm SHA256 -LiteralPath $stagedPath).Hash) {
                throw "Validated ZIP content differs from installer staging: $($entry.FullName)"
            }
        }
    }
    finally { $archive.Dispose() }
}
