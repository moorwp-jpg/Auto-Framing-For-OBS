#Requires -Version 7.0
<#
.SYNOPSIS
Creates an OBS-compatible Windows x64 release zip for obs-auto-framing.

.DESCRIPTION
The package is assembled from explicit runtime files only. By default it bundles
YOLOX-Tiny. IncludeDirectML selects the DirectML build and its runtime files.
#>
param(
    [ValidateSet("Debug", "Release", "RelWithDebInfo", "MinSizeRel")]
    [string]$BuildConfig,

    [string]$BuildDir = "build_x64",

    [string]$OutputDir = "out/release",

    [switch]$IncludeNano,

    [switch]$IncludeSmall,

    [switch]$IncludeDirectML,

    [switch]$NoChecksum,

    [ValidateSet("None", "Pt", "NestedZip", "Pdb", "UnexpectedModel", "SourceFile")]
    [string]$TestBlockedContent = "None",

    [switch]$TestOmitTiny
)

$ErrorActionPreference = "Stop"

. (Join-Path $PSScriptRoot "release_naming_common.ps1")

. (Join-Path $PSScriptRoot "artifact_integrity_common.ps1")

function ConvertTo-ProjectPath {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Path
    )

    if ([System.IO.Path]::IsPathRooted($Path)) {
        return [System.IO.Path]::GetFullPath($Path)
    }

    return [System.IO.Path]::GetFullPath((Join-Path $script:ProjectRoot $Path))
}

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

function Test-IsUnderPath {
    param(
        [Parameter(Mandatory = $true)]
        [string]$ChildPath,

        [Parameter(Mandatory = $true)]
        [string]$ParentPath
    )

    $child = [System.IO.Path]::GetFullPath($ChildPath).TrimEnd('\', '/')
    $parent = [System.IO.Path]::GetFullPath($ParentPath).TrimEnd('\', '/')

    return $child.Equals($parent, [System.StringComparison]::OrdinalIgnoreCase) -or
        $child.StartsWith($parent + [System.IO.Path]::DirectorySeparatorChar, [System.StringComparison]::OrdinalIgnoreCase)
}

function Copy-ReleaseFile {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Source,

        [Parameter(Mandatory = $true)]
        [string]$RelativeDestination
    )

    $destination = Join-Path $script:StagingRoot $RelativeDestination
    $destinationDir = Split-Path -Parent $destination
    New-Item -ItemType Directory -Force -Path $destinationDir | Out-Null
    Copy-Item -LiteralPath $Source -Destination $destination -Force
}

function Format-RelativePathForDisplay {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Root,

        [Parameter(Mandatory = $true)]
        [string]$Path
    )

    $rootFull = [System.IO.Path]::GetFullPath($Root).TrimEnd('\', '/')
    $pathFull = [System.IO.Path]::GetFullPath($Path)
    $rootPrefix = $rootFull + [System.IO.Path]::DirectorySeparatorChar

    if ($pathFull.StartsWith($rootPrefix, [System.StringComparison]::OrdinalIgnoreCase)) {
        return $pathFull.Substring($rootPrefix.Length)
    }

    return $pathFull
}

function Find-BuildOutputDir {
    param(
        [Parameter(Mandatory = $true)]
        [string]$BuildRoot,

        [Parameter(Mandatory = $true)]
        [string]$Config,

        [Parameter(Mandatory = $true)]
        [string]$PluginName
    )

    $multiConfigDir = Join-Path $BuildRoot "bin\$Config"
    $singleConfigDir = Join-Path $BuildRoot "bin"

    if (Test-Path -LiteralPath (Join-Path $multiConfigDir "$PluginName.dll")) {
        return (Resolve-Path -LiteralPath $multiConfigDir).Path
    }

    if (Test-Path -LiteralPath (Join-Path $singleConfigDir "$PluginName.dll")) {
        return (Resolve-Path -LiteralPath $singleConfigDir).Path
    }

    throw "Plugin DLL was not found for $Config. Build first with: cmake --build --preset windows-x64 --config $Config"
}

function Validate-StagedFiles {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Root,

        [Parameter(Mandatory = $true)]
        [string[]]$ExpectedRelativePaths
    )

    foreach ($relativePath in $ExpectedRelativePaths) {
        $path = Join-Path $Root $relativePath
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
            throw "Package validation failed; missing expected file: $relativePath"
        }
    }

    $expectedNormalized = @($ExpectedRelativePaths | ForEach-Object { $_.Replace('\', '/') })
    $stagedFiles = @(Get-ChildItem -LiteralPath $Root -Recurse -File -Force)
    $unexpectedFiles = @($stagedFiles | Where-Object {
        $relative = (Format-RelativePathForDisplay -Root $Root -Path $_.FullName).Replace('\', '/')
        $expectedNormalized -notcontains $relative
    })

    if ($unexpectedFiles.Count -gt 0) {
        $relativeUnexpectedFiles = $unexpectedFiles | ForEach-Object {
            Format-RelativePathForDisplay -Root $Root -Path $_.FullName
        }
        throw "Package validation failed; unexpected files entered the release staging area: $($relativeUnexpectedFiles -join ', ')"
    }

    $blockedExtensions = @(".exe", ".pdb", ".ilk", ".exp", ".lib", ".obj", ".iobj", ".ipdb", ".pt", ".zip", ".sha256")
    $blockedFiles = @($stagedFiles |
        Where-Object { $blockedExtensions -contains $_.Extension.ToLowerInvariant() })

    if ($blockedFiles.Count -gt 0) {
        $relativeBlockedFiles = $blockedFiles | ForEach-Object {
            Format-RelativePathForDisplay -Root $Root -Path $_.FullName
        }
        throw "Package validation failed; build artifacts entered the release staging area: $($relativeBlockedFiles -join ', ')"
    }

    $blockedPathPrefixes = @(
        ".cache/",
        ".git/",
        ".vs/",
        "_staging/",
        "build/",
        "build_",
        "build-x",
        "data/models/",
        "out/",
        "third_party/"
    )
    $blockedPathFiles = @($stagedFiles | Where-Object {
        $relative = (Format-RelativePathForDisplay -Root $Root -Path $_.FullName).Replace('\', '/')
        $isBlocked = $false
        foreach ($prefix in $blockedPathPrefixes) {
            if ($relative.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase)) {
                $isBlocked = $true
                break
            }
        }
        $isBlocked
    })

    if ($blockedPathFiles.Count -gt 0) {
        $relativeBlockedPathFiles = $blockedPathFiles | ForEach-Object {
            Format-RelativePathForDisplay -Root $Root -Path $_.FullName
        }
        throw "Package validation failed; blocked directories entered the release staging area: $($relativeBlockedPathFiles -join ', ')"
    }
}

function Assert-NoLocalBuildPath {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Path,

        [Parameter(Mandatory = $true)]
        [System.Collections.IDictionary]$Folders
    )

    # Search the bytes as ASCII text and as UTF-16LE text at both byte offsets.
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    $texts = @([System.Text.Encoding]::Latin1.GetString($bytes))
    if ($bytes.Length -ge 2) {
        $texts += [System.Text.Encoding]::Unicode.GetString($bytes)
        $texts += [System.Text.Encoding]::Unicode.GetString($bytes, 1, $bytes.Length - 1)
    }

    $found = [System.Collections.Generic.List[string]]::new()
    if (@($texts | Where-Object { $_ -match '(?i)[a-z]:[\\/]users[\\/]' }).Count -gt 0) {
        $found.Add("user profile path")
    }
    foreach ($name in $Folders.Keys) {
        $folder = [System.IO.Path]::GetFullPath([string]$Folders[$name]).TrimEnd('\', '/')
        $variants = @($folder.Replace('/', '\'), $folder.Replace('\', '/'))
        $hit = $false
        foreach ($text in $texts) {
            foreach ($variant in $variants) {
                if ($text.IndexOf($variant, [System.StringComparison]::OrdinalIgnoreCase) -ge 0) {
                    $hit = $true
                }
            }
        }
        if ($hit) {
            $found.Add([string]$name)
        }
    }

    if ($found.Count -gt 0) {
        $relativePath = Format-RelativePathForDisplay -Root $script:StagingRoot -Path $Path
        throw "Package validation failed; the plugin DLL contains a local build path ($($found -join ', ')): $relativePath. Configure the build without AUTO_FRAMING_DEVELOPMENT_MODEL_FALLBACK and rebuild."
    }
}

function Validate-ZipEntries {
    param(
        [Parameter(Mandatory = $true)]
        [string]$ZipPath,

        [Parameter(Mandatory = $true)]
        [string[]]$ExpectedRelativePaths
    )

    Add-Type -AssemblyName System.IO.Compression.FileSystem

    $archive = [System.IO.Compression.ZipFile]::OpenRead($ZipPath)
    try {
        $expectedEntries = @($ExpectedRelativePaths | ForEach-Object { $_.Replace('\', '/') })
        $parentEntries = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
        foreach ($entry in $expectedEntries) {
            $directory = [IO.Path]::GetDirectoryName($entry)
            while ($directory) {
                [void]$parentEntries.Add($directory.Replace('\', '/') + '/')
                $directory = [IO.Path]::GetDirectoryName($directory)
            }
        }

        $entryNames = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
        foreach ($entry in $archive.Entries) {
            $name = $entry.FullName
            if (-not $entryNames.Add($name)) {
                throw "Package validation failed; zip contains a duplicate entry: $name"
            }
            if ($name.EndsWith('/')) {
                if (-not $parentEntries.Contains($name)) {
                    throw "Package validation failed; zip contains an unexpected directory: $name"
                }
            }
            elseif ($name -cnotin $expectedEntries) {
                throw "Package validation failed; zip contains an unexpected file: $name"
            }
        }

        foreach ($expected in $expectedEntries) {
            if (-not $entryNames.Contains($expected)) {
                throw "Package validation failed; zip is missing expected entry: $expected"
            }
        }
        $fileEntries = @($archive.Entries | Where-Object { -not [string]::IsNullOrEmpty($_.Name) })

        $blockedExtensions = @(".exe", ".pdb", ".ilk", ".exp", ".lib", ".obj", ".iobj", ".ipdb", ".pt", ".zip", ".sha256")
        $blockedEntries = @($fileEntries | Where-Object {
            $extension = [System.IO.Path]::GetExtension($_.FullName).ToLowerInvariant()
            $blockedExtensions -contains $extension
        })

        if ($blockedEntries.Count -gt 0) {
            throw "Package validation failed; build artifacts entered the release zip: $($blockedEntries.FullName -join ', ')"
        }

        $blockedPathPrefixes = @(
            ".cache/",
            ".git/",
            ".vs/",
            "_staging/",
            "build/",
            "build_",
            "build-x",
            "data/models/",
            "out/",
            "third_party/"
        )
        $blockedPathEntries = @($fileEntries | Where-Object {
            $entryName = $_.FullName.Replace('\', '/')
            $isBlocked = $false
            foreach ($prefix in $blockedPathPrefixes) {
                if ($entryName.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase)) {
                    $isBlocked = $true
                    break
                }
            }
            $isBlocked
        })

        if ($blockedPathEntries.Count -gt 0) {
            throw "Package validation failed; blocked directories entered the release zip: $($blockedPathEntries.FullName -join ', ')"
        }
    }
    finally {
        $archive.Dispose()
    }
}

$script:ProjectRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot "..")).Path
$buildspecPath = Resolve-RequiredPath -Path (Join-Path $ProjectRoot "buildspec.json") -Description "Build metadata"
$buildspec = Get-Content -Raw -LiteralPath $buildspecPath | ConvertFrom-Json

$pluginName = [string]$buildspec.name
$version = [string]$buildspec.version
if ([string]::IsNullOrWhiteSpace($pluginName)) {
    throw "Build metadata is missing name."
}
if ([string]::IsNullOrWhiteSpace($version)) {
    throw "Build metadata is missing version."
}
if ($pluginName -in @(".", "..")) {
    throw "Build metadata name must be a single directory name."
}
$packageName = Get-ReleasePackageName -PluginName $pluginName -Version $version -IncludeDirectML:$IncludeDirectML

$buildRoot = ConvertTo-ProjectPath -Path $BuildDir

if (-not $PSBoundParameters.ContainsKey("BuildConfig") -or [string]::IsNullOrWhiteSpace($BuildConfig)) {
    foreach ($candidateConfig in @("RelWithDebInfo", "Release")) {
        if (Test-Path -LiteralPath (Join-Path $buildRoot "bin\$candidateConfig\$pluginName.dll")) {
            $BuildConfig = $candidateConfig
            break
        }
    }

    if ([string]::IsNullOrWhiteSpace($BuildConfig)) {
        $BuildConfig = "RelWithDebInfo"
    }
}

$buildOutputDir = Find-BuildOutputDir -BuildRoot $buildRoot -Config $BuildConfig -PluginName $pluginName
$pluginDll = Resolve-RequiredPath -Path (Join-Path $buildOutputDir "$pluginName.dll") -Description "Plugin DLL"

$cachePath = Resolve-RequiredPath -Path (Join-Path $buildRoot "CMakeCache.txt") -Description "CMakeCache.txt"
$runtimeRootLines = @(Get-Content -LiteralPath $cachePath | Where-Object { $_ -cmatch '^ONNXRUNTIME_ROOT:[^=]+=' })
if ($runtimeRootLines.Count -ne 1) {
    throw "CMakeCache.txt must contain exactly one ONNXRUNTIME_ROOT entry: $cachePath"
}
$runtimeRoot = ($runtimeRootLines[0] -split '=', 2)[1]
if ([string]::IsNullOrWhiteSpace($runtimeRoot)) {
    throw "ONNXRUNTIME_ROOT must name an existing directory in $cachePath"
}
$runtimeRoot = [IO.Path]::GetFullPath($runtimeRoot, $buildRoot)
if (-not (Test-Path -LiteralPath $runtimeRoot -PathType Container)) {
    throw "ONNXRUNTIME_ROOT directory not found: $runtimeRoot"
}

$runtimeDllNames = @("onnxruntime.dll")
$runtimeVariant = "CPU"
if ($IncludeDirectML) {
    $runtimeVariant = "DirectML"
    $runtimeDllNames += @("DirectML.dll", "onnxruntime_providers_shared.dll")
}
$runtimeDlls = [ordered]@{}
foreach ($fileName in $runtimeDllNames) {
    $buildDll = Resolve-RequiredPath -Path (Join-Path $buildOutputDir $fileName) -Description "$runtimeVariant runtime set DLL $fileName"
    $rootDll = Join-Path $runtimeRoot "lib/$fileName"
    if (-not (Test-Path -LiteralPath $rootDll -PathType Leaf) -or
        (Get-FileHash -LiteralPath $buildDll).Hash -cne (Get-FileHash -LiteralPath $rootDll).Hash) {
        throw "Build output $fileName does not match the runtime root file: $rootDll"
    }
    $runtimeDlls[$fileName] = $buildDll
}

$licenseSources = [ordered]@{
    "onnxruntime/LICENSE" = "LICENSE"
    "onnxruntime/ThirdPartyNotices.txt" = "ThirdPartyNotices.txt"
}
if ($IncludeDirectML) {
    foreach ($fileName in @("LICENSE.txt", "LICENSE-CODE.txt", "ThirdPartyNotices.txt")) {
        $licenseSources["directml/$fileName"] = "directml/$fileName"
    }
}
$runtimeLicenses = [ordered]@{}
foreach ($licensePath in $licenseSources.Keys) {
    $sourcePath = $licenseSources[$licensePath]
    $runtimeLicenses[$licensePath] = Resolve-RequiredPath -Path (Join-Path $runtimeRoot $sourcePath) -Description "Runtime license $sourcePath"
}

$cropEffect = Resolve-RequiredPath -Path (Join-Path $ProjectRoot "data\effects\crop.effect") -Description "Crop effect"
$localeFile = Resolve-RequiredPath -Path (Join-Path $ProjectRoot "data\locale\en-US.ini") -Description "English locale"
$readmeFile = Resolve-RequiredPath -Path (Join-Path $ProjectRoot "README.md") -Description "README"
$licenseFile = Resolve-RequiredPath -Path (Join-Path $ProjectRoot "LICENSE") -Description "License"
$securityPolicy = Resolve-RequiredPath -Path (Join-Path $ProjectRoot "SECURITY.md") -Description "Security policy"
$installGuide = Resolve-RequiredPath -Path (Join-Path $ProjectRoot "docs\install.md") -Description "Install guide"
$troubleshootingGuide = Resolve-RequiredPath -Path (Join-Path $ProjectRoot "docs\troubleshooting.md") -Description "Troubleshooting guide"
$thirdPartyNotices = Resolve-RequiredPath -Path (Join-Path $ProjectRoot "THIRD_PARTY_NOTICES.md") -Description "Third-party notices"

$modelNames = @("yolox_tiny.onnx")
if ($IncludeNano) {
    $modelNames += "yolox_nano.onnx"
}
if ($IncludeSmall) {
    $modelNames += "yolox_s.onnx"
}
$modelFiles = @{}
foreach ($modelName in $modelNames) {
    $modelFiles[$modelName] = Resolve-RequiredPath -Path (Join-Path $ProjectRoot "data\models\$modelName") -Description "Model file"
}

$outputDirPath = ConvertTo-ProjectPath -Path $OutputDir
New-Item -ItemType Directory -Force -Path $outputDirPath | Out-Null
$outputDirResolved = (Resolve-Path -LiteralPath $outputDirPath).Path

$zipPath = Join-Path $outputDirResolved "$packageName.zip"
$checksumPath = "$zipPath.sha256"
$stagingParent = Join-Path $outputDirResolved "staging"
$script:StagingRoot = Join-Path $stagingParent $packageName

if (-not (Test-IsUnderPath -ChildPath $StagingRoot -ParentPath $outputDirResolved)) {
    throw "Refusing to stage outside the output directory: $StagingRoot"
}

foreach ($path in @($outputDirResolved, $stagingParent, $StagingRoot)) {
    $item = Get-Item -LiteralPath $path -Force -ErrorAction SilentlyContinue
    if ($null -ne $item -and ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0) {
        throw "Refusing to stage through a reparse point: $path"
    }
}

if (Test-Path -LiteralPath $StagingRoot) {
    Remove-Item -LiteralPath $StagingRoot -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $StagingRoot | Out-Null

$expectedLayout = @(
    "obs-plugins\64bit\$pluginName.dll",
    "data\obs-plugins\$pluginName\effects\crop.effect",
    "data\obs-plugins\$pluginName\locale\en-US.ini",
    "data\obs-plugins\$pluginName\models\yolox_tiny.onnx",
    "README.md",
    "LICENSE",
    "SECURITY.md",
    "docs\install.md",
    "docs\troubleshooting.md",
    "THIRD_PARTY_NOTICES.md"
)

Copy-ReleaseFile -Source $pluginDll -RelativeDestination "obs-plugins\64bit\$pluginName.dll"
foreach ($fileName in $runtimeDlls.Keys) {
    $relativePath = "obs-plugins\64bit\$fileName"
    Copy-ReleaseFile -Source $runtimeDlls[$fileName] -RelativeDestination $relativePath
    $expectedLayout += $relativePath
}
foreach ($licensePath in $runtimeLicenses.Keys) {
    $relativePath = "data\obs-plugins\$pluginName\licenses\$licensePath"
    Copy-ReleaseFile -Source $runtimeLicenses[$licensePath] -RelativeDestination $relativePath
    $expectedLayout += $relativePath
}
Copy-ReleaseFile -Source $cropEffect -RelativeDestination "data\obs-plugins\$pluginName\effects\crop.effect"
Copy-ReleaseFile -Source $localeFile -RelativeDestination "data\obs-plugins\$pluginName\locale\en-US.ini"
Copy-ReleaseFile -Source $readmeFile -RelativeDestination "README.md"
Copy-ReleaseFile -Source $licenseFile -RelativeDestination "LICENSE"
Copy-ReleaseFile -Source $securityPolicy -RelativeDestination "SECURITY.md"
Copy-ReleaseFile -Source $installGuide -RelativeDestination "docs\install.md"
Copy-ReleaseFile -Source $troubleshootingGuide -RelativeDestination "docs\troubleshooting.md"
Copy-ReleaseFile -Source $thirdPartyNotices -RelativeDestination "THIRD_PARTY_NOTICES.md"

foreach ($modelName in $modelNames) {
    $relativeModelPath = "data\obs-plugins\$pluginName\models\$modelName"
    Copy-ReleaseFile -Source $modelFiles[$modelName] -RelativeDestination $relativeModelPath
    if ($expectedLayout -notcontains $relativeModelPath) {
        $expectedLayout += $relativeModelPath
    }
}

if ($TestOmitTiny) {
    Remove-Item -LiteralPath (Join-Path $StagingRoot "data\obs-plugins\$pluginName\models\yolox_tiny.onnx") -Force
}

$testInjection = switch ($TestBlockedContent) {
    "Pt" { "unexpected.pt" }
    "NestedZip" { "unexpected.zip" }
    "Pdb" { "unexpected.pdb" }
    "UnexpectedModel" { "data\obs-plugins\$pluginName\models\unexpected.onnx" }
    "SourceFile" { "src\unexpected.cpp" }
    default { $null }
}
if ($null -ne $testInjection) {
    $testInjectionPath = Join-Path $StagingRoot $testInjection
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $testInjectionPath) | Out-Null
    Set-Content -LiteralPath $testInjectionPath -Value "package policy test fixture" -Encoding Ascii
}

Validate-StagedFiles -Root $StagingRoot -ExpectedRelativePaths $expectedLayout
Assert-NoLocalBuildPath -Path (Join-Path $StagingRoot "obs-plugins\64bit\$pluginName.dll") -Folders ([ordered]@{
    "project folder" = $ProjectRoot
    "build folder" = $buildRoot
})
Assert-PackagedArtifactPins -Root $StagingRoot -PluginName $pluginName -IncludeDirectML:$IncludeDirectML

Remove-ReleaseOutputWithSidecar -Path $zipPath -OutputRoot $outputDirResolved

$stagedItems = @(Get-ChildItem -LiteralPath $StagingRoot | Select-Object -ExpandProperty FullName)
Compress-Archive -LiteralPath $stagedItems -DestinationPath $zipPath -Force
try {
    Validate-ZipEntries -ZipPath $zipPath -ExpectedRelativePaths $expectedLayout
    Assert-ZipArtifactPins -ZipPath $zipPath -PluginName $pluginName -IncludeDirectML:$IncludeDirectML
}
catch {
    if ((Test-Path -LiteralPath $zipPath) -and (Test-IsUnderPath -ChildPath $zipPath -ParentPath $outputDirResolved)) {
        Remove-Item -LiteralPath $zipPath -Force
    }
    throw
}

if (-not $NoChecksum) {
    $hash = Get-FileHash -Algorithm SHA256 -LiteralPath $zipPath
    "$($hash.Hash.ToLowerInvariant()) *$([System.IO.Path]::GetFileName($zipPath))" |
        Set-Content -LiteralPath $checksumPath -NoNewline -Encoding ASCII
}

Write-Host "Created release package:"
Write-Host "  $zipPath"
if (-not $NoChecksum) {
    Write-Host "  $checksumPath"
}
Write-Host "Bundled models:"
foreach ($modelName in $modelNames) {
    Write-Host "  $modelName"
}
if ($IncludeDirectML) {
    Write-Host "Bundled DirectML runtime DLLs:"
    foreach ($fileName in $runtimeDlls.Keys) {
        Write-Host "  $fileName"
    }
    Write-Host "Bundled runtime licenses:"
    foreach ($licensePath in $runtimeLicenses.Keys) {
        Write-Host "  data/obs-plugins/$pluginName/licenses/$licensePath"
    }
}
