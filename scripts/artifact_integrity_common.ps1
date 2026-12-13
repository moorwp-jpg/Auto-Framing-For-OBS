$ErrorActionPreference = "Stop"

function Read-ArtifactManifest {
    param(
        # Alternate manifests are for offline test fixtures; packaging uses the default reviewed file.
        [string]$ManifestPath = (Join-Path $PSScriptRoot "artifact_manifest.json")
    )

    $entries = @(Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json)
    if ($entries.Count -eq 0) {
        throw "Artifact manifest must not be empty."
    }
    $seen = @{}
    foreach ($entry in $entries) {
        foreach ($field in @("id", "version", "url", "fileName", "sha256", "size", "confirmation")) {
            if ($null -eq $entry.PSObject.Properties[$field]) {
                throw "Artifact manifest entry is missing '$field'."
            }
        }
        if ($entry.id -isnot [string] -or [string]::IsNullOrWhiteSpace($entry.id) -or
            $entry.version -isnot [string] -or [string]::IsNullOrWhiteSpace($entry.version)) {
            throw "Artifact manifest id and version must be non-empty strings."
        }
        $uri = $null
        if ($entry.url -isnot [string] -or -not [uri]::TryCreate($entry.url, [UriKind]::Absolute, [ref]$uri) -or
            $uri.Scheme -cne "https") {
            throw "Artifact manifest URL must use https: $($entry.id) $($entry.version)."
        }
        if ($entry.sha256 -isnot [string] -or $entry.sha256 -cnotmatch '^[0-9a-f]{64}$') {
            throw "Artifact manifest SHA-256 must contain 64 lowercase hexadecimal characters."
        }
        if (($entry.size -isnot [int64] -and $entry.size -isnot [int32]) -or $entry.size -le 0) {
            throw "Artifact manifest size must be a positive integer."
        }
        if ($entry.fileName -isnot [string] -or [string]::IsNullOrWhiteSpace($entry.fileName) -or
            $entry.fileName -match '[\\/]' -or $entry.fileName -in @(".", "..")) {
            throw "Artifact manifest fileName must be a leaf file name."
        }
        if (@($entry.confirmation).Count -eq 0 -or
            @($entry.confirmation | Where-Object { $_ -notin @("orchestrator-prior", "github-digest", "nuget-sha512") }).Count -gt 0) {
            throw "Artifact manifest confirmation must name the matched evidence."
        }
        if ($null -ne $entry.PSObject.Properties["members"]) {
            if ($entry.members -isnot [array]) { throw "Artifact manifest members must be an array." }
            $memberPaths = @{}
            foreach ($member in $entry.members) {
                foreach ($field in @("path", "role", "sha256", "size")) {
                    if ($null -eq $member -or $null -eq $member.PSObject.Properties[$field]) {
                        throw "Artifact manifest member is missing '$field'."
                    }
                }
                if ($member.role -cnotin @("onnxruntime-cpu", "onnxruntime-providers-shared", "onnxruntime-directml", "directml")) {
                    throw "Artifact manifest member must have a known role."
                }
                if ($member.path -isnot [string] -or [string]::IsNullOrWhiteSpace($member.path) -or
                    [IO.Path]::IsPathRooted($member.path) -or $member.path -match '(^|[\\/])\.\.([\\/]|$)') {
                    throw "Artifact manifest member must have a relative path without '..'."
                }
                if ($member.sha256 -isnot [string] -or $member.sha256 -cnotmatch '^[0-9a-f]{64}$') {
                    throw "Artifact manifest member SHA-256 must contain 64 lowercase hexadecimal characters."
                }
                if (($member.size -isnot [int64] -and $member.size -isnot [int32]) -or $member.size -le 0) {
                    throw "Artifact manifest member size must be a positive integer."
                }
                $memberPath = $member.path.Replace('\', '/')
                if ($memberPaths.ContainsKey($memberPath)) { throw "Artifact manifest contains a duplicate member path." }
                $memberPaths[$memberPath] = $true
            }
        }

        # A length prefix keeps distinct id/version pairs distinct even if a value contains a separator.
        $key = "$($entry.id.Length):$($entry.id)$($entry.version)"
        if ($seen.ContainsKey($key)) {
            throw "Artifact manifest contains duplicate id+version: $($entry.id) $($entry.version)."
        }
        $seen[$key] = $true
    }
    foreach ($entry in $entries) {
        $isDirectMlRuntime = $entry.id -ceq "Microsoft.ML.OnnxRuntime.DirectML"
        $field = $entry.PSObject.Properties["directmlVersion"]
        if (-not $isDirectMlRuntime) {
            if ($null -ne $field) { throw "Artifact manifest directmlVersion is only valid on a DirectML nupkg entry." }
            continue
        }
        if ($null -eq $field -or $entry.directmlVersion -isnot [string] -or
            $entry.directmlVersion -cnotmatch '^\d+\.\d+\.\d+(?:-[0-9A-Za-z][0-9A-Za-z.-]*)?(?:\+[0-9A-Za-z][0-9A-Za-z.-]*)?$') {
            throw "Artifact manifest DirectML nupkg requires a valid directmlVersion."
        }
        $dependency = @($entries | Where-Object { $_.id -ceq "Microsoft.AI.DirectML" -and $_.version -ceq $entry.directmlVersion })
        if ($dependency.Count -ne 1) { throw "Artifact manifest directmlVersion must name an existing Microsoft.AI.DirectML entry." }
    }

    return $entries
}

function Get-PinnedArtifact {
    param(
        [Parameter(Mandatory = $true)][string]$Id,
        [Parameter(Mandatory = $true)][string]$Version
    )

    $entries = @(Read-ArtifactManifest)
    $selected = @($entries | Where-Object { $_.id -ceq $Id -and $_.version -ceq $Version })
    if ($selected.Count -ne 1) {
        throw "No pinned SHA-256 for $Id $Version; add a reviewed entry to scripts/artifact_manifest.json."
    }
    return $selected[0]
}

function Assert-FileSha256 {
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [Parameter(Mandatory = $true)][string]$Expected,
        [Parameter(Mandatory = $true)][string]$Description
    )

    $actual = if (Test-Path -LiteralPath $Path -PathType Leaf) {
        (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    else { "<missing>" }
    if ($actual -cne $Expected) {
        throw "$Description SHA-256 mismatch: expected $Expected; actual $actual."
    }
}

function Save-VerifiedArtifact {
    param(
        [Parameter(Mandatory = $true)]$Artifact,
        [Parameter(Mandatory = $true)][string]$DestinationPath,
        [scriptblock]$Downloader = {
            param($Url, $Path)
            Invoke-WebRequest -Uri $Url -OutFile $Path -ErrorAction Stop
        }
    )

    $destination = [IO.Path]::GetFullPath($DestinationPath)
    if (Test-Path -LiteralPath $destination -PathType Leaf) {
        $existingHash = (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($existingHash -ceq $Artifact.sha256 -and (Get-Item -LiteralPath $destination).Length -eq $Artifact.size) {
            Write-Host "Reusing verified artifact: $($Artifact.fileName)"
            return $destination
        }
    }
    $parent = Split-Path -Parent $destination
    New-Item -ItemType Directory -Force -Path $parent | Out-Null
    $temporary = Join-Path $parent (".artifact-" + [guid]::NewGuid().ToString("N") + ".download")
    $actualSize = "<unavailable>"
    $actualHash = "<unavailable>"
    try {
        $stream = [IO.File]::Open($temporary, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
        $stream.Dispose()
        & $Downloader $Artifact.url $temporary | Out-Null
        $actualSize = (Get-Item -LiteralPath $temporary).Length
        $actualHash = (Get-FileHash -LiteralPath $temporary -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($actualSize -ne $Artifact.size -or $actualHash -cne $Artifact.sha256) {
            throw "Artifact $($Artifact.id) $($Artifact.version) integrity mismatch: expected SHA-256 $($Artifact.sha256), size $($Artifact.size); actual SHA-256 $actualHash, size $actualSize."
        }
        if (Test-Path -LiteralPath $destination) {
            [IO.File]::Move($temporary, $destination, $true)
        }
        else {
            [IO.File]::Move($temporary, $destination)
        }
        return $destination
    }
    catch {
        throw "Artifact $($Artifact.id) $($Artifact.version) failed: expected SHA-256 $($Artifact.sha256), size $($Artifact.size); actual SHA-256 $actualHash, size $actualSize. $($_.Exception.Message)"
    }
    finally {
        if (Test-Path -LiteralPath $temporary) {
            Remove-Item -LiteralPath $temporary -Force
        }
    }
}

function Resolve-PackagedRuntimeSet {
    param([object[]]$Artifacts, [string]$RuntimeHash, $RuntimeSize, [bool]$IncludeDirectML)

    $role = if ($IncludeDirectML) { "onnxruntime-directml" } else { "onnxruntime-cpu" }
    $id = if ($IncludeDirectML) { "Microsoft.ML.OnnxRuntime.DirectML" } else { "onnxruntime-win-x64" }
    $candidates = @(foreach ($artifact in $Artifacts | Where-Object { $_.id -ceq $id }) {
            foreach ($member in @($artifact.members | Where-Object { $_.role -ceq $role })) {
                [pscustomobject]@{ Artifact = $artifact; Member = $member }
            }
        })
    $matches = @($candidates | Where-Object { $_.Member.sha256 -ceq $RuntimeHash -and $_.Member.size -eq $RuntimeSize })
    if ($matches.Count -ne 1) {
        $expected = if ($candidates.Count) { @($candidates | ForEach-Object { $_.Member.sha256 }) -join " or " } else { "<no matching pin>" }
        throw "Packaged artifact 'obs-plugins/64bit/onnxruntime.dll' runtime set unresolved or ambiguous ($($matches.Count) matches); role $role; expected SHA-256 $expected; actual SHA-256 $RuntimeHash; actual size $RuntimeSize."
    }
    $selected = $matches[0].Artifact
    $base = @($Artifacts | Where-Object { $_.id -ceq "onnxruntime-win-x64" -and $_.version -ceq $selected.version })
    if ($base.Count -ne 1) { throw "Runtime set ORT $($selected.version) requires exactly one version-matched CPU archive." }
    $directMl = $null
    $name = "ORT $($selected.version) CPU"
    if ($IncludeDirectML) {
        $dependencies = @($Artifacts | Where-Object { $_.id -ceq "Microsoft.AI.DirectML" -and $_.version -ceq $selected.directmlVersion })
        if ($dependencies.Count -ne 1) { throw "Runtime set ORT $($selected.version) requires its declared DirectML $($selected.directmlVersion)." }
        $directMl = $dependencies[0]
        $name = "ORT $($selected.version) / DirectML $($selected.directmlVersion)"
    }
    return [pscustomobject]@{ Name = $name; Runtime = $selected; Base = $base[0]; DirectML = $directMl }
}

function Get-PackagedArtifactRequirements {
    param([object[]]$Artifacts, [string[]]$Paths, [string]$PluginName, [bool]$IncludeDirectML, [string]$RuntimeHash, $RuntimeSize)

    if ([string]::IsNullOrWhiteSpace($PluginName) -or $PluginName -match '[\\/]' -or $PluginName -in @(".", "..")) {
        throw "PluginName must be a single directory name."
    }
    $set = Resolve-PackagedRuntimeSet -Artifacts $Artifacts -RuntimeHash $RuntimeHash -RuntimeSize $RuntimeSize -IncludeDirectML $IncludeDirectML
    $runtimeRoles = [ordered]@{
        "obs-plugins/64bit/onnxruntime.dll" = [pscustomobject]@{ Role = $(if ($IncludeDirectML) { "onnxruntime-directml" } else { "onnxruntime-cpu" }); Artifact = $set.Runtime }
    }
    if ($IncludeDirectML) {
        $runtimeRoles["obs-plugins/64bit/DirectML.dll"] = [pscustomobject]@{ Role = "directml"; Artifact = $set.DirectML }
        $runtimeRoles["obs-plugins/64bit/onnxruntime_providers_shared.dll"] = [pscustomobject]@{ Role = "onnxruntime-providers-shared"; Artifact = $set.Base }
    }
    $requirements = New-Object System.Collections.Generic.List[object]
    foreach ($path in $runtimeRoles.Keys) {
        $selection = $runtimeRoles[$path]
        $pins = @($selection.Artifact.members | Where-Object { $_.role -ceq $selection.Role })
        $requirements.Add([pscustomobject]@{ Path = $path; Required = "runtime set $($set.Name); role $($selection.Role)"; Pins = $pins })
    }
    $modelPattern = '^data/obs-plugins/' + [regex]::Escape($PluginName) + '/models/(yolox_[^/]+\.onnx)$'
    foreach ($path in $Paths) {
        $normalized = $path.Replace('\', '/')
        if ($normalized -match $modelPattern) {
            $fileName = $Matches[1]
            $pins = @($Artifacts | Where-Object { $_.fileName -ceq $fileName })
            $requirements.Add([pscustomobject]@{ Path = $normalized; Required = "pin $fileName"; Pins = $pins })
        }
    }
    return $requirements.ToArray()
}

function Assert-PackagedPinMatch {
    param([string]$Name, [string]$Required, [object[]]$Pins, [string]$ActualHash, $ActualSize, [string]$ReadFailure = "")

    $matched = @($Pins | Where-Object { $_.sha256 -ceq $ActualHash -and $_.size -eq $ActualSize })
    if ($matched.Count -eq 0) {
        $expectedHashes = if ($Pins.Count -gt 0) { @($Pins | ForEach-Object { $_.sha256 }) -join " or " } else { "<no matching pin>" }
        $expectedSizes = if ($Pins.Count -gt 0) { @($Pins | ForEach-Object { $_.size }) -join " or " } else { "<no matching pin>" }
        throw "Packaged artifact '$Name' requires $Required; expected SHA-256 $expectedHashes; actual SHA-256 $ActualHash; expected size $expectedSizes; actual size $ActualSize. $ReadFailure"
    }
}

function Get-StagedArtifactFacts {
    param([string]$Path)

    $hash = "<missing>"
    $size = "<missing>"
    $failure = ""
    if (Test-Path -LiteralPath $Path -PathType Leaf) {
        try {
            $hash = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
            $size = (Get-Item -LiteralPath $Path).Length
        }
        catch {
            $hash = "<unavailable>"
            $size = "<unavailable>"
            $failure = $_.Exception.Message
        }
    }
    return [pscustomobject]@{ Hash = $hash; Size = $size; Failure = $failure }
}

function Get-ZipArtifactFacts {
    param([object[]]$Files, [string]$Path)

    $entries = @($Files | Where-Object { $_.FullName.Replace('\', '/') -ceq $Path })
    $hash = "<missing>"
    $size = "<missing>"
    $failure = ""
    if ($entries.Count -eq 1) {
        $stream = $null
        $algorithm = [Security.Cryptography.SHA256]::Create()
        try {
            $stream = $entries[0].Open()
            $hash = [BitConverter]::ToString($algorithm.ComputeHash($stream)).Replace("-", "").ToLowerInvariant()
            $size = $entries[0].Length
        }
        catch {
            $hash = "<unavailable>"
            $size = "<unavailable>"
            $failure = $_.Exception.Message
        }
        finally {
            if ($null -ne $stream) { $stream.Dispose() }
            $algorithm.Dispose()
        }
    }
    elseif ($entries.Count -gt 1) {
        $hash = "<duplicate entries>"
        $size = "<ambiguous>"
    }
    return [pscustomobject]@{ Hash = $hash; Size = $size; Failure = $failure }
}

function Assert-PackagedArtifactPins {
    param(
        [Parameter(Mandatory = $true)][string]$Root,
        [Parameter(Mandatory = $true)][string]$PluginName,
        [switch]$IncludeDirectML,
        [string]$ManifestPath = (Join-Path $PSScriptRoot "artifact_manifest.json")
    )

    $artifacts = @(Read-ArtifactManifest -ManifestPath $ManifestPath)
    $rootFull = [IO.Path]::GetFullPath($Root).TrimEnd('\', '/')
    $rootPrefix = $rootFull + [IO.Path]::DirectorySeparatorChar
    $modelsRoot = Join-Path $rootFull ("data/obs-plugins/" + $PluginName + "/models")
    $paths = @(if (Test-Path -LiteralPath $modelsRoot -PathType Container) {
            Get-ChildItem -LiteralPath $modelsRoot -File -Filter "yolox_*.onnx" | ForEach-Object {
                $_.FullName.Substring($rootPrefix.Length).Replace('\', '/')
            }
        })
    $runtimePath = "obs-plugins/64bit/onnxruntime.dll"
    $runtime = Get-StagedArtifactFacts -Path (Join-Path $rootFull $runtimePath)
    $requirements = @(Get-PackagedArtifactRequirements -Artifacts $artifacts -Paths $paths -PluginName $PluginName -IncludeDirectML ([bool]$IncludeDirectML) -RuntimeHash $runtime.Hash -RuntimeSize $runtime.Size)
    foreach ($requirement in $requirements) {
        $facts = if ($requirement.Path -ceq $runtimePath) { $runtime } else { Get-StagedArtifactFacts -Path (Join-Path $rootFull $requirement.Path) }
        Assert-PackagedPinMatch -Name $requirement.Path -Required $requirement.Required -Pins $requirement.Pins -ActualHash $facts.Hash -ActualSize $facts.Size -ReadFailure $facts.Failure
    }
}

function Assert-ZipArtifactPins {
    param(
        [Parameter(Mandatory = $true)][string]$ZipPath,
        [Parameter(Mandatory = $true)][string]$PluginName,
        [switch]$IncludeDirectML,
        [string]$ManifestPath = (Join-Path $PSScriptRoot "artifact_manifest.json")
    )

    $artifacts = @(Read-ArtifactManifest -ManifestPath $ManifestPath)
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [IO.Compression.ZipFile]::OpenRead($ZipPath)
    try {
        $files = @($archive.Entries | Where-Object { -not [string]::IsNullOrEmpty($_.Name) })
        $paths = @($files | ForEach-Object { $_.FullName.Replace('\', '/') })
        $runtimePath = "obs-plugins/64bit/onnxruntime.dll"
        $runtime = Get-ZipArtifactFacts -Files $files -Path $runtimePath
        $requirements = @(Get-PackagedArtifactRequirements -Artifacts $artifacts -Paths $paths -PluginName $PluginName -IncludeDirectML ([bool]$IncludeDirectML) -RuntimeHash $runtime.Hash -RuntimeSize $runtime.Size)
        foreach ($requirement in $requirements) {
            $facts = if ($requirement.Path -ceq $runtimePath) { $runtime } else { Get-ZipArtifactFacts -Files $files -Path $requirement.Path }
            Assert-PackagedPinMatch -Name $requirement.Path -Required $requirement.Required -Pins $requirement.Pins -ActualHash $facts.Hash -ActualSize $facts.Size -ReadFailure $facts.Failure
        }
    }
    finally {
        $archive.Dispose()
    }
}
