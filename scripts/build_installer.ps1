#Requires -Version 7.0
[CmdletBinding()]
param(
    [string]$OutputDir = "out/release",
    [string]$InnoSetupPath,
    [switch]$NoChecksum
)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "installer_policy.ps1")
. (Join-Path $PSScriptRoot "release_naming_common.ps1")

function ConvertTo-ProjectPath {
    param([Parameter(Mandatory = $true)][string]$Path)

    if ([System.IO.Path]::IsPathRooted($Path)) {
        return [System.IO.Path]::GetFullPath($Path)
    }
    return [System.IO.Path]::GetFullPath((Join-Path $script:ProjectRoot $Path))
}

function Resolve-InnoSetupCompiler {
    param([string]$ExplicitPath)

    if (-not [string]::IsNullOrWhiteSpace($ExplicitPath)) {
        $candidate = ConvertTo-ProjectPath -Path $ExplicitPath
        if (-not (Test-Path -LiteralPath $candidate -PathType Leaf)) {
            throw "Inno Setup compiler not found at the explicit path: $candidate"
        }
        return $candidate
    }

    $command = Get-Command ISCC.exe -ErrorAction SilentlyContinue
    if ($null -ne $command) {
        return $command.Source
    }

    foreach ($candidate in @(
        (Join-Path ${env:ProgramFiles(x86)} "Inno Setup 6\ISCC.exe"),
        (Join-Path $env:ProgramFiles "Inno Setup 6\ISCC.exe"),
        (Join-Path $env:LOCALAPPDATA "Programs\Inno Setup 6\ISCC.exe")
    )) {
        if (-not [string]::IsNullOrWhiteSpace($candidate) -and
            (Test-Path -LiteralPath $candidate -PathType Leaf)) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }

    throw "Inno Setup 6 (ISCC.exe) was not found. Install Inno Setup 6 from https://jrsoftware.org/isdl.php or pass -InnoSetupPath."
}

function ConvertTo-InnoString {
    param([AllowEmptyString()][Parameter(Mandatory = $true)][string]$Value)
    return "'" + $Value.Replace("'", "''") + "'"
}

function Add-InnoStateFunction {
    param(
        [Collections.Generic.List[string]]$Lines,
        [string]$Name,
        [string]$Type,
        [object[]]$States,
        [scriptblock]$Value,
        [switch]$Record
    )

    $parameters = if ($Record) { "State, Index: Integer" } else { "State: Integer" }
    $selector = if ($Record) { "State * 100 + Index" } else { "State" }
    $Lines.Add("function $Name($parameters): $Type;")
    $Lines.Add("begin")
    $Lines.Add("  case $selector of")
    for ($state = 0; $state -lt $States.Count; $state++) {
        if ($Record) {
            for ($index = 0; $index -lt $States[$state].Records.Count; $index++) {
                $key = $state * 100 + $index
                $Lines.Add("    $($key): Result := $(& $Value $States[$state].Records[$index]);")
            }
        }
        else {
            $Lines.Add("    $($state): Result := $(& $Value $States[$state]);")
        }
    }
    $Lines.Add("  else")
    $Lines.Add("    RaiseException('Invalid compiled payload state or index');")
    $Lines.Add("  end;")
    $Lines.Add("end;")
    $Lines.Add("")
}

function New-InnoPayloadPolicyInclude {
    param([object[]]$States, [int]$EditionState, [string]$Path)

    $state = $States[$EditionState]
    $policy = $state.Records
    $lines = [Collections.Generic.List[string]]::new()
    $lines.Add("{ Generated from installer/payload-policy.json and validated staging. }")
    $lines.Add("const")
    $lines.Add("  CompiledState = $EditionState;")
    $lines.Add("  CompiledStateCount = $($States.Count);")
    $lines.Add("  CompiledEdition = $(ConvertTo-InnoString $state.Edition);")
    $lines.Add("  CompiledPayloadCount = $($policy.Count);")
    $lines.Add("  CompiledMaxPayloadCount = $($States[2].Records.Count);")
    $lines.Add("")

    Add-InnoStateFunction $lines "StateVersion" "String" $States { param($item) ConvertTo-InnoString $item.Version }
    Add-InnoStateFunction $lines "StateSchema" "String" $States { param($item) ConvertTo-InnoString $item.SchemaVersion }
    Add-InnoStateFunction $lines "StateEdition" "String" $States { param($item) ConvertTo-InnoString $item.Edition }
    Add-InnoStateFunction $lines "StateFileCount" "Integer" $States { param($item) $item.Records.Count }
    foreach ($field in @(
        @{ Name = "Id"; Type = "String"; Value = { param($item) ConvertTo-InnoString $item.Id } },
        @{ Name = "RelativePath"; Type = "String"; Value = { param($item) ConvertTo-InnoString $item.RelativePath } },
        @{ Name = "InstalledHash"; Type = "String"; Value = { param($item) ConvertTo-InnoString $item.InstalledHash } },
        @{ Name = "Shared"; Type = "Boolean"; Value = { param($item) $item.Shared.ToString() } },
        @{ Name = "RemoveOnUninstall"; Type = "Boolean"; Value = { param($item) $item.RemoveOnUninstall.ToString() } }
    )) {
        Add-InnoStateFunction $lines "StatePayload$($field.Name)" $field.Type $States $field.Value -Record
        $lines.Add("function Payload$($field.Name)(Index: Integer): $($field.Type);")
        $lines.Add("begin")
        $lines.Add("  Result := StatePayload$($field.Name)(CompiledState, Index);")
        $lines.Add("end;")
        $lines.Add("")
    }

    $lines.Add("function PayloadRecognizesManualHash(Index: Integer; Hash: String): Boolean;")
    $lines.Add("begin")
    $lines.Add("  Result := False;")
    $lines.Add("  case Index of")
    for ($index = 0; $index -lt $policy.Count; $index++) {
        $item = $policy[$index]
        if (-not $item.RecognizedManualUpgrade) { continue }
        $hashes = @($item.InstalledHash) + @($item.PreviousHashes)
        $expression = @($hashes | Select-Object -Unique | ForEach-Object {
            "(CompareText(Hash, $(ConvertTo-InnoString $_)) = 0)"
        }) -join " or "
        $lines.Add("    $($index): Result := $expression;")
    }
    $lines.Add("  end;")
    $lines.Add("end;")
    Set-Content -LiteralPath $Path -Value $lines -Encoding Ascii
}

function Assert-InnoFileEntries {
    param([string]$Text, [object[]]$Policy)

    $filesSection = [regex]::Match($Text, '(?ms)^\[Files\]\r?$(.*?)(?=^\[)')
    $entries = @($filesSection.Groups[1].Value -split '\r?\n' | Where-Object { $_ -clike 'Source:*' })
    for ($index = 0; $index -lt $Policy.Count; $index++) {
        $item = $Policy[$index]
        $destination = Split-Path -Parent $item.RelativePath
        $line = 'Source: "{#StagingRoot}\' + $item.StagingPath + '"; DestDir: "{app}\' + $destination +
            '"; Flags: ignoreversion uninsneveruninstall; Check: ShouldInstallPayload(' + $index + ')'
        if ($line -cne $entries[$index]) {
            throw "Inno Setup [Files] entry does not match payload descriptor '$($item.Id)'."
        }
    }
}

$script:ProjectRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot "..")).Path
$buildspecPath = Join-Path $ProjectRoot "buildspec.json"
$installerScript = Join-Path $ProjectRoot "installer\obs-auto-framing.iss"
$buildspec = Get-Content -Raw -LiteralPath $buildspecPath | ConvertFrom-Json

$pluginName = [string]$buildspec.name
$displayName = [string]$buildspec.displayName
$version = [string]$buildspec.version
$releaseChannel = [string]$buildspec.releaseChannel
$publisher = [string]$buildspec.author
if ([string]::IsNullOrWhiteSpace($pluginName) -or
    [string]::IsNullOrWhiteSpace($displayName) -or
    [string]::IsNullOrWhiteSpace($version) -or
    [string]::IsNullOrWhiteSpace($releaseChannel) -or
    [string]::IsNullOrWhiteSpace($publisher)) {
    throw "buildspec.json is missing required installer metadata."
}
if (-not (Test-Path -LiteralPath $installerScript -PathType Leaf)) {
    throw "Inno Setup script not found: $installerScript"
}

$installerText = Get-Content -Raw -LiteralPath $installerScript
if ($installerText -notmatch '#define ExpectedAppVersion "([^"]+)"') {
    throw "Installer script does not declare ExpectedAppVersion."
}
if ($Matches[1] -cne $version) {
    throw "Version mismatch: buildspec.json is $version but installer expects $($Matches[1])."
}

$outputPath = ConvertTo-ProjectPath -Path $OutputDir
$editions = [ordered]@{}
foreach ($edition in "cpu", "directml") {
    $directml = $edition -ceq "directml"
    $package = Get-ReleasePackageName -PluginName $pluginName -Version $version -IncludeDirectML:$directml
    $installer = Get-ReleaseInstallerBaseName -PluginName $pluginName -Version $version -IncludeDirectML:$directml
    $zip = Join-Path $outputPath "$package.zip"
    $stagingPath = Join-Path $outputPath "staging/$package"
    Assert-ReleaseChecksum -ArtifactPath $zip -ChecksumPath "$zip.sha256"
    Assert-InstallerStaging -StagingRoot $stagingPath -Edition $edition
    Assert-StagingMatchesZip -StagingRoot $stagingPath -ZipPath $zip
    $policy = @(Get-ResolvedInstallerPayloadPolicy -StagingRoot $stagingPath -Edition $edition)
    Assert-InnoFileEntries -Text $installerText -Policy $policy
    $editions[$edition] = @{
        name = $installer
        installerPath = Join-Path $outputPath "$installer.exe"
        staging = $stagingPath
        policy = $policy
    }
}
$states = @(Get-InstallerKnownStates -CpuPolicy $editions.cpu.policy -DirectMLPolicy $editions.directml.policy)

$iscc = Resolve-InnoSetupCompiler -ExplicitPath $InnoSetupPath
$minimumInnoVersion = [version]"6.7.3"
$detectedInnoVersion = Get-InnoSetupVersion -CompilerPath $iscc
Write-Host "Inno Setup compiler:"
Write-Host "  Path: $iscc"
Write-Host "  Version: $detectedInnoVersion"
Write-Host "  Minimum supported: $minimumInnoVersion"
if (-not (Test-InnoSetupMinimumVersion -Detected $detectedInnoVersion -Minimum $minimumInnoVersion)) {
    throw "Inno Setup $minimumInnoVersion or newer is required. Detected: $detectedInnoVersion Compiler: $iscc"
}

$stateIndex = 1
foreach ($edition in $editions.Keys) {
    $includeDirectory = Join-Path $ProjectRoot "out/installer-build/$edition"
    New-Item -ItemType Directory -Path $includeDirectory -Force | Out-Null
    $include = Join-Path $includeDirectory "payload-policy.generated.iss"
    New-InnoPayloadPolicyInclude -States $states -EditionState $stateIndex -Path $include
    $editions[$edition].include = $include
    $stateIndex++
}

foreach ($item in $editions.Values) {
    Remove-ReleaseOutputWithSidecar -Path $item.installerPath -OutputRoot $outputPath
}
try {
    foreach ($edition in $editions.Keys) {
        $item = $editions[$edition]
        $isccArguments = @(
            "/Qp",
            "/DReleaseEdition=$edition",
            "/DStagingRoot=$($item.staging)",
            "/DOutputDir=$outputPath",
            "/DOutputBaseFilename=$($item.name)",
            "/DAppVersion=$version",
            "/DReleaseChannel=$releaseChannel",
            "/DAppPublisher=$publisher",
            "/DPolicyIncludePath=$($item.include)",
            $installerScript
        )
        & $iscc @isccArguments
        if ($LASTEXITCODE -ne 0) {
            throw "Inno Setup compilation for $edition failed with exit code $LASTEXITCODE."
        }
        if (-not (Test-Path -LiteralPath $item.installerPath -PathType Leaf)) {
            throw "Inno Setup did not produce the expected installer: $($item.installerPath)"
        }
    }
    if (-not $NoChecksum) {
        foreach ($item in $editions.Values) {
            $hash = (Get-FileHash -LiteralPath $item.installerPath).Hash.ToLowerInvariant()
            "$hash *$([IO.Path]::GetFileName($item.installerPath))" |
                Set-Content -LiteralPath "$($item.installerPath).sha256" -NoNewline -Encoding Ascii
        }
    }
}
catch {
    foreach ($item in $editions.Values) {
        Remove-ReleaseOutputWithSidecar -Path $item.installerPath -OutputRoot $outputPath
    }
    throw
}

foreach ($edition in $editions.Keys) {
    $item = $editions[$edition]
    Write-Host "Created $edition public Windows installer from validated staging:"
    Write-Host "  Staging: $($item.staging)"
    Write-Host "  Installer: $($item.installerPath)"
    if (-not $NoChecksum) { Write-Host "  Checksum: $($item.installerPath).sha256" }
}
Write-Host "  Version: $version $releaseChannel"
Write-Host "  Model: yolox_tiny.onnx"
