$ErrorActionPreference = "Stop"

function Get-ExactNuGetDependencyVersion {
    param(
        [Parameter(Mandatory = $true)]
        [string]$NuspecPath,

        [Parameter(Mandatory = $true)]
        [string]$PackageId
    )

    if (-not (Test-Path -LiteralPath $NuspecPath -PathType Leaf)) {
        throw "NuGet package metadata was not found: $NuspecPath"
    }

    [xml]$nuspec = Get-Content -LiteralPath $NuspecPath -Raw
    $matches = @($nuspec.SelectNodes("//*[local-name()='dependency']") | Where-Object {
            [string]$_.id -ieq $PackageId
        })
    if ($matches.Count -eq 0) {
        throw "NuGet metadata must declare exactly one '$PackageId' dependency; found 0."
    }
    if ($matches.Count -gt 1) {
        $groupedMatches = @($matches | Where-Object {
                $_.ParentNode.LocalName -eq "group" -and
                $null -ne $_.ParentNode.Attributes["targetFramework"]
            })
        $frameworks = @($groupedMatches | ForEach-Object { [string]$_.ParentNode.Attributes["targetFramework"].Value } | Select-Object -Unique)
        $versions = @($matches | ForEach-Object { ([string]$_.version).Trim() } | Select-Object -Unique)
        if ($groupedMatches.Count -ne $matches.Count -or $frameworks.Count -ne $matches.Count -or $versions.Count -ne 1) {
            throw "NuGet metadata must declare exactly one unambiguous '$PackageId' dependency; found $($matches.Count)."
        }
    }

    $versionSpecification = ([string]$matches[0].version).Trim()
    if ([string]::IsNullOrWhiteSpace($versionSpecification)) {
        throw "NuGet metadata dependency '$PackageId' is missing a deterministic version."
    }

    $exactVersion = $versionSpecification
    if ($versionSpecification -match '^\[([^\[\],()]+)\]$') {
        $exactVersion = $Matches[1]
    }
    elseif ($versionSpecification -match '[\[\],()\*]' -or $versionSpecification -match '\s') {
        throw "NuGet metadata dependency '$PackageId' must use a plain or bracketed exact version; got '$versionSpecification'."
    }

    if ($exactVersion -notmatch '^\d+\.\d+\.\d+(?:-[0-9A-Za-z][0-9A-Za-z.-]*)?(?:\+[0-9A-Za-z][0-9A-Za-z.-]*)?$') {
        throw "NuGet metadata dependency '$PackageId' has a malformed or non-exact version '$versionSpecification'."
    }

    return $exactVersion
}

function Resolve-DirectMlX64NativeDll {
    param(
        [Parameter(Mandatory = $true)]
        [string]$PackageRoot
    )

    if (-not (Test-Path -LiteralPath $PackageRoot -PathType Container)) {
        throw "Extracted Microsoft.AI.DirectML package directory was not found: $PackageRoot"
    }

    # Microsoft.AI.DirectML defines this exact desktop Windows x64 package path.
    $preferred = Join-Path $PackageRoot "bin/x64-win/DirectML.dll"
    if (Test-Path -LiteralPath $preferred -PathType Leaf) {
        return (Resolve-Path -LiteralPath $preferred).Path
    }

    $allCandidates = @(Get-ChildItem -LiteralPath $PackageRoot -Recurse -File -Filter "DirectML.dll")
    $x64Candidates = @($allCandidates | Where-Object {
            $_.FullName -match '(?i)(^|[\\/])(x64-win|win-x64)([\\/]|$)'
        })
    if ($x64Candidates.Count -gt 1) {
        throw "Microsoft.AI.DirectML package has ambiguous x64 DirectML.dll candidates and no deterministic package-contract path."
    }
    if ($x64Candidates.Count -eq 1) {
        throw "Microsoft.AI.DirectML package x64 DirectML.dll is not at its required bin/x64-win package-contract path."
    }

    throw "Microsoft.AI.DirectML package does not contain the required win-x64 DirectML.dll."
}

function Resolve-DirectMlPackageNativeFile {
    param(
        [Parameter(Mandatory = $true)]
        [string]$PackageRoot,

        [Parameter(Mandatory = $true)]
        [string]$FileName
    )

    if (-not (Test-Path -LiteralPath $PackageRoot -PathType Container)) {
        throw "Extracted DirectML ONNX Runtime package directory was not found: $PackageRoot"
    }

    $candidates = @(Get-ChildItem -LiteralPath $PackageRoot -Recurse -File -Filter $FileName | Where-Object {
            $_.FullName -match '(?i)(^|[\\/])runtimes[\\/]win-x64[\\/]native[\\/]' + [regex]::Escape($FileName) + '$'
        })
    if ($candidates.Count -ne 1) {
        throw "DirectML ONNX Runtime package must contain exactly one win-x64 native $FileName; found $($candidates.Count)."
    }
    return $candidates[0].FullName
}

function Resolve-BaseRuntimeFile {
    param(
        [Parameter(Mandatory = $true)]
        [string]$BaseRuntimeRoot,

        [Parameter(Mandatory = $true)]
        [string]$RelativePath
    )

    $path = Join-Path $BaseRuntimeRoot $RelativePath
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "Staged base ONNX Runtime package is missing required file: $RelativePath"
    }
    return (Resolve-Path -LiteralPath $path).Path
}

function Assert-X64PortableExecutable {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Path,

        [Parameter(Mandatory = $true)]
        [string]$Description
    )

    $bytes = [System.IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -lt 64 -or $bytes[0] -ne 0x4d -or $bytes[1] -ne 0x5a) {
        throw "$Description is not a valid PE file."
    }
    $peOffset = [System.BitConverter]::ToInt32($bytes, 60)
    if ($peOffset -lt 0 -or $peOffset + 6 -gt $bytes.Length -or
        [System.BitConverter]::ToUInt32($bytes, $peOffset) -ne 0x00004550) {
        throw "$Description has an invalid PE header."
    }
    $machine = [System.BitConverter]::ToUInt16($bytes, $peOffset + 4)
    if ($machine -ne 0x8664) {
        throw "$Description is not x64 (PE machine 0x$($machine.ToString('X4')))."
    }
    return "x64"
}

function Assert-FileVersionPrefix {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Path,

        [Parameter(Mandatory = $true)]
        [string]$ExpectedPrefix,

        [Parameter(Mandatory = $true)]
        [string]$Description
    )

    $fileVersion = ([System.Diagnostics.FileVersionInfo]::GetVersionInfo($Path).FileVersion).Trim()
    if ([string]::IsNullOrWhiteSpace($fileVersion) -or -not $fileVersion.StartsWith($ExpectedPrefix, [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "$Description file version '$fileVersion' is inconsistent with expected '$ExpectedPrefix'."
    }
    return $fileVersion
}

function New-VerifiedRuntimeFileEntry {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Source,

        [Parameter(Mandatory = $true)]
        [string]$RelativePath,

        [Parameter(Mandatory = $true)]
        [string]$Description
    )

    if (-not (Test-Path -LiteralPath $Source -PathType Leaf)) {
        throw "$Description source file was not found: $Source"
    }

    if ([System.IO.Path]::IsPathRooted($RelativePath) -or $RelativePath -match '(^|[\\/])\.\.([\\/]|$)') {
        throw "$Description has an unsafe runtime relative path: $RelativePath"
    }

    $sourceHash = (Get-FileHash -LiteralPath $Source -Algorithm SHA256).Hash
    return [pscustomobject]@{
        Source = (Resolve-Path -LiteralPath $Source).Path
        RelativePath = $RelativePath
        Description = $Description
        Sha256 = $sourceHash.ToLowerInvariant()
    }
}

function Install-TransactionalRuntimeFiles {
    param(
        [Parameter(Mandatory = $true)]
        [object[]]$FileEntries,

        [Parameter(Mandatory = $true)]
        [string]$DestinationRoot,

        [Parameter(Mandatory = $true)]
        [string]$TransactionRoot,

        [int]$FailAfterCopies = 0
    )

    if ($FileEntries.Count -eq 0) {
        throw "Runtime installation requires at least one staged file."
    }
    $relativePaths = @($FileEntries | ForEach-Object { [string]$_.RelativePath })
    if (($relativePaths | Select-Object -Unique).Count -ne $relativePaths.Count) {
        throw "Runtime installation contains duplicate destination paths."
    }
    foreach ($entry in $FileEntries) {
        if (-not (Test-Path -LiteralPath $entry.Source -PathType Leaf)) {
            throw "$($entry.Description) staged source file was not found: $($entry.Source)"
        }
        $sourceHash = (Get-FileHash -LiteralPath $entry.Source -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($sourceHash -cne $entry.Sha256) {
            throw "$($entry.Description) staged source hash changed before installation."
        }
    }

    New-Item -ItemType Directory -Force -Path $TransactionRoot | Out-Null
    $operationRoot = Join-Path $TransactionRoot ("onnxruntime-directml-install-" + [guid]::NewGuid().ToString("N"))
    $backupRoot = Join-Path $operationRoot "backup"
    $createdDirectories = New-Object System.Collections.Generic.List[string]
    $records = New-Object System.Collections.Generic.List[object]
    $copiedCount = 0
    try {
        New-Item -ItemType Directory -Force -Path $backupRoot | Out-Null
        foreach ($entry in $FileEntries) {
            $destination = Join-Path $DestinationRoot $entry.RelativePath
            $destinationDirectory = Split-Path -Parent $destination
            $missingDirectories = New-Object System.Collections.Generic.List[string]
            $cursor = $destinationDirectory
            while (-not [string]::IsNullOrWhiteSpace($cursor) -and -not (Test-Path -LiteralPath $cursor)) {
                $missingDirectories.Add($cursor)
                $parent = Split-Path -Parent $cursor
                if ($parent -eq $cursor) { break }
                $cursor = $parent
            }
            New-Item -ItemType Directory -Force -Path $destinationDirectory | Out-Null
            foreach ($directory in $missingDirectories) { $createdDirectories.Add($directory) }

            $backup = Join-Path $backupRoot ([string]$records.Count)
            $existed = Test-Path -LiteralPath $destination -PathType Leaf
            $originalHash = $null
            if ($existed) {
                Copy-Item -LiteralPath $destination -Destination $backup -Force
                $originalHash = (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash.ToLowerInvariant()
            }
            $records.Add([pscustomobject]@{ Destination = $destination; Backup = $backup; Existed = $existed; OriginalHash = $originalHash })

            Copy-Item -LiteralPath $entry.Source -Destination $destination -Force
            $installedHash = (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($installedHash -cne $entry.Sha256) {
                throw "$($entry.Description) hash verification failed after installation."
            }
            ++$copiedCount
            if ($FailAfterCopies -gt 0 -and $copiedCount -ge $FailAfterCopies) {
                throw "Injected runtime installation failure after $copiedCount copied file(s)."
            }
        }

        foreach ($entry in $FileEntries) {
            $destination = Join-Path $DestinationRoot $entry.RelativePath
            $destinationHash = if (Test-Path -LiteralPath $destination -PathType Leaf) {
                (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash.ToLowerInvariant()
            }
            else { $null }
            if ($destinationHash -cne $entry.Sha256) {
                throw "$($entry.Description) final installation verification failed."
            }
        }
    }
    catch {
        for ($index = $records.Count - 1; $index -ge 0; --$index) {
            $record = $records[$index]
            if (Test-Path -LiteralPath $record.Destination -PathType Leaf) {
                Remove-Item -LiteralPath $record.Destination -Force
            }
            if ($record.Existed) {
                Copy-Item -LiteralPath $record.Backup -Destination $record.Destination -Force
                $restoredHash = (Get-FileHash -LiteralPath $record.Destination -Algorithm SHA256).Hash.ToLowerInvariant()
                if ($restoredHash -cne $record.OriginalHash) {
                    throw "Runtime installation rollback failed for $($record.Destination)."
                }
            }
        }
        foreach ($directory in @($createdDirectories | Sort-Object Length -Descending -Unique)) {
            if ((Test-Path -LiteralPath $directory -PathType Container) -and
                (@(Get-ChildItem -LiteralPath $directory -Force).Count -eq 0)) {
                Remove-Item -LiteralPath $directory -Force
            }
        }
        throw
    }
    finally {
        if (Test-Path -LiteralPath $operationRoot) {
            Remove-Item -LiteralPath $operationRoot -Recurse -Force
        }
    }

    return $FileEntries
}

function Install-TransactionalRuntimeTree {
    param(
        [Parameter(Mandatory = $true)][object[]]$FileEntries,
        [Parameter(Mandatory = $true)][string]$DestinationRoot,
        [ValidateSet("None", "Copy", "BackupRename", "FinalRename")]
        [string]$FailAfterStep = "None"
    )

    if ($FileEntries.Count -eq 0) { throw "Runtime tree installation requires staged files." }
    $seen = @{}
    foreach ($entry in $FileEntries) {
        $relative = [string]$entry.RelativePath
        if ([string]::IsNullOrWhiteSpace($relative) -or [IO.Path]::IsPathRooted($relative) -or
            $relative -match '(^|[\\/])\.\.?([\\/]|$)' -or $seen.ContainsKey($relative.Replace('\', '/'))) {
            throw "Runtime tree contains an unsafe or duplicate relative path: $relative"
        }
        $seen[$relative.Replace('\', '/')] = $true
        if (-not (Test-Path -LiteralPath $entry.Source -PathType Leaf) -or
            (Get-FileHash -LiteralPath $entry.Source -Algorithm SHA256).Hash.ToLowerInvariant() -cne $entry.Sha256) {
            throw "$($entry.Description) staged source hash changed before tree installation."
        }
    }

    function Test-RuntimeTree {
        param([string]$Root, [object[]]$Expected)
        if (-not (Test-Path -LiteralPath $Root -PathType Container)) { return $false }
        $files = @(Get-ChildItem -LiteralPath $Root -Recurse -File -Force)
        $actualPaths = @($files | ForEach-Object { [IO.Path]::GetRelativePath($Root, $_.FullName).Replace('\', '/') } | Sort-Object)
        $expectedPaths = @($Expected | ForEach-Object { $_.RelativePath.Replace('\', '/') } | Sort-Object)
        if ($files.Count -ne $Expected.Count) { return $false }
        if ($files.Count -eq 0) { return $true }
        if (@(Compare-Object $expectedPaths $actualPaths -CaseSensitive).Count -ne 0) { return $false }
        foreach ($file in $Expected) {
            if ((Get-FileHash -LiteralPath (Join-Path $Root $file.RelativePath) -Algorithm SHA256).Hash.ToLowerInvariant() -cne $file.Sha256) {
                return $false
            }
        }
        return $true
    }

    $destination = [IO.Path]::GetFullPath($DestinationRoot).TrimEnd('\', '/')
    $parent = [IO.Path]::GetDirectoryName($destination)
    if ([string]::IsNullOrWhiteSpace($parent)) { throw "Runtime destination cannot be a filesystem root." }
    if (Test-Path -LiteralPath $destination) {
        if (-not (Test-Path -LiteralPath $destination -PathType Container)) { throw "Runtime destination is not a directory." }
        $items = @((Get-Item -LiteralPath $destination -Force)) + @(Get-ChildItem -LiteralPath $destination -Recurse -Force)
        if (@($items | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint }).Count -ne 0) {
            throw "Runtime tree replacement does not traverse reparse points."
        }
    }
    if (Test-RuntimeTree -Root $destination -Expected $FileEntries) {
        Write-Host "Reusing exact installed runtime tree; file set and SHA-256 values match."
        return $FileEntries
    }

    $original = @(if (Test-Path -LiteralPath $destination) {
            Get-ChildItem -LiteralPath $destination -File -Recurse -Force | ForEach-Object {
                New-VerifiedRuntimeFileEntry -Source $_.FullName -RelativePath ([IO.Path]::GetRelativePath($destination, $_.FullName)) -Description "Original runtime file"
            }
        })
    $token = [guid]::NewGuid().ToString("N")
    $newTree = Join-Path $parent (".runtime-tree-" + $token + "-new")
    $backupTree = Join-Path $parent (".runtime-tree-" + $token + "-backup")
    $newOwned = $false
    $backupOwned = $false
    $installedNew = $false

    function Remove-OwnedRuntimeTree {
        param([string]$Path, [bool]$Owned)
        $full = [IO.Path]::GetFullPath($Path)
        if (-not $Owned -or ($full -cne $newTree -and $full -cne $backupTree) -or
            [IO.Path]::GetDirectoryName($full) -cne $parent) {
            throw "Refusing deletion of an unowned runtime transaction path: $Path"
        }
        if (Test-Path -LiteralPath $full) {
            $items = @((Get-Item -LiteralPath $full -Force)) + @(Get-ChildItem -LiteralPath $full -Force -Recurse)
            if (@($items | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint }).Count -ne 0) {
                throw "Refusing recursive deletion through a runtime transaction reparse point."
            }
            Remove-Item -LiteralPath $full -Recurse -Force
        }
    }

    try {
        New-Item -ItemType Directory -Force -Path $parent | Out-Null
        New-Item -ItemType Directory -Path $newTree | Out-Null
        $newOwned = $true
        foreach ($entry in $FileEntries) {
            $target = Join-Path $newTree $entry.RelativePath
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent $target) | Out-Null
            Copy-Item -LiteralPath $entry.Source -Destination $target
            if ($FailAfterStep -eq "Copy") { throw "Injected runtime tree failure after Copy." }
        }
        if (-not (Test-RuntimeTree -Root $newTree -Expected $FileEntries)) { throw "Copied runtime tree verification failed." }

        if (Test-Path -LiteralPath $destination) {
            [IO.Directory]::Move($destination, $backupTree)
            $backupOwned = $true
            if ($FailAfterStep -eq "BackupRename") { throw "Injected runtime tree failure after BackupRename." }
        }
        [IO.Directory]::Move($newTree, $destination)
        $newOwned = $false
        $installedNew = $true
        if ($FailAfterStep -eq "FinalRename") { throw "Injected runtime tree failure after FinalRename." }
        if (-not (Test-RuntimeTree -Root $destination -Expected $FileEntries)) { throw "Final runtime tree verification failed." }

        # Keep the original directory until the entire published replacement has verified.
        if ($backupOwned) {
            Remove-OwnedRuntimeTree -Path $backupTree -Owned $backupOwned
            $backupOwned = $false
        }
    }
    catch {
        $primary = $_
        $cleanupErrors = New-Object System.Collections.Generic.List[string]
        try {
            if ($installedNew) {
                # Reclaim the new tree under its owned staging name; never recursively delete DestinationRoot.
                [IO.Directory]::Move($destination, $newTree)
                $newOwned = $true
                $installedNew = $false
            }
            if ($backupOwned) {
                [IO.Directory]::Move($backupTree, $destination)
                $backupOwned = $false
                if (-not (Test-RuntimeTree -Root $destination -Expected $original)) { throw "Restored original runtime tree did not verify." }
            }
        }
        catch { $cleanupErrors.Add($_.Exception.Message) }
        try {
            if ($newOwned) { Remove-OwnedRuntimeTree -Path $newTree -Owned $newOwned }
        }
        catch { $cleanupErrors.Add($_.Exception.Message) }
        if ($cleanupErrors.Count -gt 0) {
            throw "$($primary.Exception.Message) Runtime tree rollback/cleanup failed: $($cleanupErrors -join '; '). Backup location: $backupTree"
        }
        throw $primary
    }

    return $FileEntries
}

function Get-ManifestDirectMlVersion {
    param(
        [Parameter(Mandatory = $true)][string]$NuspecPath,
        [Parameter(Mandatory = $true)]$RuntimeArtifact
    )

    $declared = Get-ExactNuGetDependencyVersion -NuspecPath $NuspecPath -PackageId "Microsoft.AI.DirectML"
    if ($declared -cne $RuntimeArtifact.directmlVersion) {
        throw "ORT $($RuntimeArtifact.version) nuspec/manifest DirectML mismatch: declared $declared; manifest $($RuntimeArtifact.directmlVersion)."
    }
    return $RuntimeArtifact.directmlVersion
}
