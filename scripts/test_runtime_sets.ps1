[CmdletBinding()]
param()

$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
. (Join-Path $PSScriptRoot "artifact_integrity_common.ps1")
. (Join-Path $PSScriptRoot "onnxruntime_directml_acquisition_common.ps1")
function Invoke-WebRequest { throw "Network prohibited in runtime-set tests." }

function Assert-SetFailure([scriptblock]$Action, [string]$Pattern, [string]$Name) {
    try { & $Action | Out-Null }
    catch {
        if ($_.Exception.Message -notmatch $Pattern) { throw "$Name unexpected failure: $($_.Exception.Message)" }
        Write-Host "PASS: $Name"
        return
    }
    throw "$Name unexpectedly accepted."
}
function Write-SetBytes([string]$Path, [byte[]]$Bytes) {
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Path) | Out-Null
    [IO.File]::WriteAllBytes($Path, $Bytes)
}
function New-SetPin([string]$Id, [string]$Version, [string]$FileName, $Members) {
    return [ordered]@{ id = $Id; version = $Version; url = "https://example.invalid/$FileName"; fileName = $FileName; sha256 = ("0" * 64); size = 1; confirmation = @("github-digest"); members = @($Members) }
}
function New-SetMember([string]$Role, [byte]$Value) {
    $algorithm = [Security.Cryptography.SHA256]::Create()
    try { $hash = [Convert]::ToHexString($algorithm.ComputeHash([byte[]]@($Value))).ToLowerInvariant() }
    finally { $algorithm.Dispose() }
    return @{ path = "$Role.dll"; role = $Role; sha256 = $hash; size = 1 }
}
function Save-SetManifest($Entries) {
    ConvertTo-Json -InputObject @($Entries) -Depth 12 | Set-Content -LiteralPath $manifestPath -Encoding utf8
}
function Copy-SetManifest($Entries) {
    return @(ConvertTo-Json -InputObject @($Entries) -Depth 12 | ConvertFrom-Json)
}
function Assert-SetPackage([bool]$DirectML) {
    Assert-PackagedArtifactPins -Root $packageRoot -PluginName fixture -IncludeDirectML:$DirectML -ManifestPath $manifestPath
    $zip = Join-Path $testRoot ("package-" + [guid]::NewGuid().ToString("N") + ".zip")
    Compress-Archive -Path (Join-Path $packageRoot "*") -DestinationPath $zip
    Assert-ZipArtifactPins -ZipPath $zip -PluginName fixture -IncludeDirectML:$DirectML -ManifestPath $manifestPath
}
function Assert-BothSetFailures([bool]$DirectML, [string]$Pattern, [string]$Name) {
    Assert-SetFailure { Assert-PackagedArtifactPins -Root $packageRoot -PluginName fixture -IncludeDirectML:$DirectML -ManifestPath $manifestPath } $Pattern "$Name staged"
    $zip = Join-Path $testRoot ("negative-" + [guid]::NewGuid().ToString("N") + ".zip")
    Compress-Archive -Path (Join-Path $packageRoot "*") -DestinationPath $zip
    Assert-SetFailure { Assert-ZipArtifactPins -ZipPath $zip -PluginName fixture -IncludeDirectML:$DirectML -ManifestPath $manifestPath } $Pattern "$Name ZIP"
}

foreach ($scriptName in @("download_onnxruntime.ps1", "download_onnxruntime_directml.ps1")) {
    $tokens = $null
    $parseErrors = $null
    $ast = [System.Management.Automation.Language.Parser]::ParseFile((Join-Path $PSScriptRoot $scriptName), [ref]$tokens, [ref]$parseErrors)
    if ($parseErrors.Count -ne 0) { throw "$scriptName failed to parse." }
    $parameter = @($ast.ParamBlock.Parameters | Where-Object { $_.Name.VariablePath.UserPath -ceq "Version" })
    if ($parameter.Count -ne 1 -or $parameter[0].DefaultValue -isnot [System.Management.Automation.Language.StringConstantExpressionAst] -or $parameter[0].DefaultValue.Value -cne "1.24.4") {
        throw "$scriptName must default Version to 1.24.4."
    }
    Write-Host "PASS: $scriptName default runtime version"
}
$reviewedEntries = @(Get-Content -LiteralPath (Join-Path $PSScriptRoot "artifact_manifest.json") -Raw | ConvertFrom-Json)
$ortVersion = "1.24.4"
$dmlVersion = "1.15.4"
foreach ($id in @("onnxruntime-win-x64", "Microsoft.ML.OnnxRuntime.DirectML")) {
    $entry = @($reviewedEntries | Where-Object { $_.id -ceq $id -and $_.version -ceq $ortVersion })
    if ($entry.Count -ne 1) { throw "Missing or ambiguous $id $ortVersion." }
    if ($id -ceq "Microsoft.ML.OnnxRuntime.DirectML" -and $entry[0].directmlVersion -cne $dmlVersion) { throw "Unexpected DirectML dependency for ORT $ortVersion." }
}
$dependency = @($reviewedEntries | Where-Object { $_.id -ceq "Microsoft.AI.DirectML" -and $_.version -ceq $dmlVersion })
if ($dependency.Count -ne 1) { throw "Missing or ambiguous DirectML $dmlVersion." }
Write-Host "PASS: reviewed runtime set $ortVersion / $dmlVersion"

$testRoot = Join-Path ([IO.Path]::GetTempPath()) ("runtime-sets-" + [guid]::NewGuid().ToString("N"))
$manifestPath = Join-Path $testRoot "manifest.json"
$packageRoot = Join-Path $testRoot "package"
$runtimePath = Join-Path $packageRoot "obs-plugins/64bit/onnxruntime.dll"
$directPath = Join-Path $packageRoot "obs-plugins/64bit/DirectML.dll"
$providerPath = Join-Path $packageRoot "obs-plugins/64bit/onnxruntime_providers_shared.dll"
try {
    New-Item -ItemType Directory -Path $testRoot | Out-Null
    $entries = @()
    foreach ($i in 0..1) {
        $v = @("1.18.1", "1.24.4")[$i]
        $d = @("1.14.1", "1.15.4")[$i]
        $offset = $i * 10
        $entries += New-SetPin "onnxruntime-win-x64" $v "cpu-$v.zip" @((New-SetMember "onnxruntime-cpu" (1 + $offset)), (New-SetMember "onnxruntime-providers-shared" (2 + $offset)))
        $entry = New-SetPin "Microsoft.ML.OnnxRuntime.DirectML" $v "ort-dml-$v.nupkg" @((New-SetMember "onnxruntime-directml" (3 + $offset)))
        $entry.directmlVersion = $d
        $entries += $entry
        $entries += New-SetPin "Microsoft.AI.DirectML" $d "dml-$d.nupkg" @((New-SetMember "directml" (4 + $offset)))
    }
    Save-SetManifest $entries
    foreach ($i in 0..1) {
        $o = $i * 10
        Write-SetBytes $runtimePath ([byte[]]@(1 + $o))
        Assert-SetPackage $false
        Write-Host "PASS: CPU set $i staged and ZIP"
        Write-SetBytes $runtimePath ([byte[]]@(3 + $o))
        Write-SetBytes $providerPath ([byte[]]@(2 + $o))
        Write-SetBytes $directPath ([byte[]]@(4 + $o))
        Assert-SetPackage $true
        Write-Host "PASS: DirectML set $i staged and ZIP"
    }
    Write-SetBytes $directPath ([byte[]]@(4))
    Assert-BothSetFailures $true 'DirectML.dll.*runtime set ORT 1.24.4 / DirectML 1.15.4.*expected SHA-256.*actual SHA-256' "candidate rejects old DirectML"
    Write-SetBytes $runtimePath ([byte[]]@(3))
    Write-SetBytes $providerPath ([byte[]]@(2))
    Write-SetBytes $directPath ([byte[]]@(14))
    Assert-BothSetFailures $true 'DirectML.dll.*runtime set ORT 1.18.1 / DirectML 1.14.1.*expected SHA-256.*actual SHA-256' "baseline rejects new DirectML"
    Write-SetBytes $runtimePath ([byte[]]@(13))
    Assert-BothSetFailures $true 'onnxruntime_providers_shared.dll.*runtime set ORT 1.24.4.*expected SHA-256.*actual SHA-256' "candidate rejects old provider"
    Write-SetBytes $runtimePath ([byte[]]@(255))
    Assert-BothSetFailures $true 'runtime set unresolved or ambiguous.*0 matches.*expected SHA-256.*actual SHA-256' "missing primary pin"
    Write-SetBytes $runtimePath ([byte[]]@(3))
    $ambiguous = Copy-SetManifest $entries
    $ambiguous[4].members[0].sha256 = $ambiguous[1].members[0].sha256
    Save-SetManifest $ambiguous
    Assert-BothSetFailures $true 'runtime set unresolved or ambiguous.*2 matches' "ambiguous primary pin"

    foreach ($case in @("missing", "malformed", "wrong-type", "unknown", "cpu-field", "dependency-field")) {
        $bad = Copy-SetManifest $entries
        switch ($case) {
            "missing" { $bad[1].PSObject.Properties.Remove("directmlVersion") }
            "malformed" { $bad[1].directmlVersion = "[1.14.1]" }
            "wrong-type" { $bad[1].directmlVersion = 1141 }
            "unknown" { $bad[1].directmlVersion = "9.9.9" }
            "cpu-field" { $bad[0] | Add-Member directmlVersion "1.14.1" }
            "dependency-field" { $bad[2] | Add-Member directmlVersion "1.14.1" }
        }
        Save-SetManifest $bad
        Assert-SetFailure { Read-ArtifactManifest -ManifestPath $manifestPath } 'directmlVersion' "manifest rejects $case"
    }
    Save-SetManifest $entries
    [void](Read-ArtifactManifest -ManifestPath $manifestPath)
    Write-Host "PASS: publisher confirmation values and both explicit dependencies accepted"

    # Run the actual acquisition entry with only base staging substituted. Mismatch
    # must occur before any destination edit or dependency acquisition.
    $repo = Join-Path $testRoot "acquisition"
    $scripts = Join-Path $repo "scripts"
    New-Item -ItemType Directory -Path $scripts -Force | Out-Null
    foreach ($name in @("download_onnxruntime_directml.ps1", "artifact_integrity_common.ps1", "onnxruntime_directml_acquisition_common.ps1")) {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot $name) -Destination $scripts
    }
    @'
param([string]$Version, [string]$Destination)
$ErrorActionPreference = "Stop"
$r = Join-Path (Split-Path -Parent $PSScriptRoot) $Destination
New-Item -ItemType Directory -Force -Path (Join-Path $r "include"),(Join-Path $r "lib") | Out-Null
[IO.File]::WriteAllBytes((Join-Path $r "include/fixture.h"), [byte[]]@(1))
[IO.File]::WriteAllBytes((Join-Path $r "lib/onnxruntime.lib"), [byte[]]@(2))
[IO.File]::WriteAllBytes((Join-Path $r "lib/onnxruntime_providers_shared.dll"), [byte[]]@(3))
'@ | Set-Content -LiteralPath (Join-Path $scripts "download_onnxruntime.ps1") -Encoding utf8
    $nupkgRoot = Join-Path $testRoot "nupkg"
    Write-SetBytes (Join-Path $nupkgRoot "runtimes/win-x64/native/onnxruntime.dll") ([byte[]]@(9))
    '<package><metadata><dependencies><dependency id="Microsoft.AI.DirectML" version="1.15.4" /></dependencies></metadata></package>' | Set-Content (Join-Path $nupkgRoot "fixture.nuspec")
    $cache = Join-Path $repo "third_party/_downloads"
    New-Item -ItemType Directory -Force -Path $cache | Out-Null
    $archivePath = Join-Path $cache "ort-dml-1.18.1.nupkg"
    [IO.Compression.ZipFile]::CreateFromDirectory($nupkgRoot, $archivePath)
    $acquire = Copy-SetManifest $entries
    $acquire[1].sha256 = (Get-FileHash -LiteralPath $archivePath).Hash.ToLowerInvariant()
    $acquire[1].size = (Get-Item -LiteralPath $archivePath).Length
    ConvertTo-Json -InputObject $acquire -Depth 12 | Set-Content (Join-Path $scripts "artifact_manifest.json")
    $destination = Join-Path $repo "destination/lib/keep.dll"
    Write-SetBytes $destination ([byte[]]@(97, 98))
    $before = (Get-FileHash -LiteralPath $destination).Hash
    Assert-SetFailure { & (Join-Path $scripts "download_onnxruntime_directml.ps1") -Version 1.18.1 -Destination destination } 'ORT 1.18.1 nuspec/manifest DirectML mismatch: declared 1.15.4; manifest 1.14.1' "actual entry rejects dependency mismatch"
    if ((Get-FileHash -LiteralPath $destination).Hash -cne $before -or @(Get-ChildItem (Join-Path $repo "destination") -File -Recurse).Count -ne 1) { throw "Dependency mismatch changed the destination." }
    Write-Host "PASS: mismatch preserves exact destination"
    foreach ($spec in @("1.14.1", "[1.14.1]")) {
        ('<package><metadata><dependencies><dependency id="Microsoft.AI.DirectML" version="' + $spec + '" /></dependencies></metadata></package>') | Set-Content (Join-Path $testRoot "exact.nuspec")
        $value = Get-ManifestDirectMlVersion -NuspecPath (Join-Path $testRoot "exact.nuspec") -RuntimeArtifact ([pscustomobject]@{ version = "1.18.1"; directmlVersion = "1.14.1" })
        if ($value -cne "1.14.1") { throw "Manifest version not selected." }
    }

    $cpuRepo = Join-Path $testRoot "cpu-acquisition"
    $cpuScripts = Join-Path $cpuRepo "scripts"
    New-Item -ItemType Directory -Path $cpuScripts -Force | Out-Null
    foreach ($name in @("download_onnxruntime.ps1", "artifact_integrity_common.ps1", "onnxruntime_directml_acquisition_common.ps1")) {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot $name) -Destination $cpuScripts
    }

    $cpuPackage = Join-Path $testRoot "cpu-nupkg"
    $cpuCache = Join-Path $cpuRepo "third_party/_downloads"
    New-Item -ItemType Directory -Path $cpuCache -Force | Out-Null
    $cpuArchive = Join-Path $cpuCache "cpu-fixture.nupkg"
    $nativeDll = "runtimes/win-x64/native/onnxruntime.dll"
    $providerDll = "runtimes/win-x64/native/onnxruntime_providers_shared.dll"
    $cpuMember = New-SetMember "onnxruntime-cpu" 1
    $cpuMember.path = $nativeDll
    $providerMember = New-SetMember "onnxruntime-providers-shared" 2
    $providerMember.path = $providerDll
    $cpuPin = New-SetPin "onnxruntime-win-x64" "1.24.4" "cpu-fixture.nupkg" @($cpuMember, $providerMember)
    $cpuPin.confirmation = @("nuget-sha512")
    $cpuManifest = Join-Path $cpuScripts "artifact_manifest.json"
    $cpuDestination = Join-Path $cpuRepo "runtime"
    $cpuDownloader = Join-Path $cpuScripts "download_onnxruntime.ps1"

    Write-SetBytes (Join-Path $cpuPackage $nativeDll) ([byte[]]@(1))
    Write-SetBytes (Join-Path $cpuPackage $providerDll) ([byte[]]@(2))
    Write-SetBytes (Join-Path $cpuPackage "runtimes/win-x64/native/onnxruntime.lib") ([byte[]]@(3))
    Write-SetBytes (Join-Path $cpuPackage "runtimes/win-x64/native/onnxruntime_providers_shared.lib") ([byte[]]@(4))
    Write-SetBytes (Join-Path $cpuPackage "build/native/include/onnxruntime_cxx_api.h") ([byte[]]@(5))
    Write-SetBytes (Join-Path $cpuPackage "build/native/include/fixture.h") ([byte[]]@(6))
    Write-SetBytes (Join-Path $cpuPackage "LICENSE") ([byte[]]@(7))
    Write-SetBytes (Join-Path $cpuPackage "ThirdPartyNotices.txt") ([byte[]]@(8))
    Write-SetBytes (Join-Path $cpuPackage "build/native/include/ignore.txt") ([byte[]]@(9))
    Write-SetBytes (Join-Path $cpuPackage "runtimes/win-arm64/native/onnxruntime.dll") ([byte[]]@(10))

    function Save-CpuFixturePackage {
        [IO.File]::Delete($cpuArchive)
        [IO.Compression.ZipFile]::CreateFromDirectory($cpuPackage, $cpuArchive)
        $cpuPin.sha256 = (Get-FileHash -LiteralPath $cpuArchive -Algorithm SHA256).Hash.ToLowerInvariant()
        $cpuPin.size = (Get-Item -LiteralPath $cpuArchive).Length
        ConvertTo-Json -InputObject @($cpuPin) -Depth 12 | Set-Content -LiteralPath $cpuManifest -Encoding utf8
    }

    $expectedCpuTree = @{
        "lib/onnxruntime.dll" = 1
        "lib/onnxruntime_providers_shared.dll" = 2
        "lib/onnxruntime.lib" = 3
        "lib/onnxruntime_providers_shared.lib" = 4
        "include/onnxruntime_cxx_api.h" = 5
        "include/fixture.h" = 6
        "LICENSE" = 7
        "ThirdPartyNotices.txt" = 8
    }
    function Assert-CpuFixtureTree([string]$Name) {
        $files = @(Get-ChildItem -LiteralPath $cpuDestination -File -Recurse -Force)
        if ($files.Count -ne $expectedCpuTree.Count) { throw "$Name has an unexpected file count." }
        foreach ($relativePath in $expectedCpuTree.Keys) {
            $bytes = [IO.File]::ReadAllBytes((Join-Path $cpuDestination $relativePath))
            if ($bytes.Length -ne 1 -or $bytes[0] -ne $expectedCpuTree[$relativePath]) {
                throw "$Name has unexpected content in $relativePath."
            }
        }
        Write-Host "PASS: $Name"
    }

    Save-CpuFixturePackage
    & $cpuDownloader -Destination runtime
    Assert-CpuFixtureTree "CPU NuGet installs the exact mapped tree"

    Remove-Item -LiteralPath (Join-Path $cpuPackage $nativeDll)
    Save-CpuFixturePackage
    Assert-SetFailure { & $cpuDownloader -Destination runtime } 'package member runtimes/win-x64/native/onnxruntime.dll SHA-256 mismatch: .*actual <missing>' "CPU NuGet rejects a missing runtime DLL"
    Assert-CpuFixtureTree "Missing CPU DLL preserves the destination"

    Write-SetBytes (Join-Path $cpuPackage $nativeDll) ([byte[]]@(1))
    Write-SetBytes (Join-Path $cpuPackage $providerDll) ([byte[]]@(255))
    Save-CpuFixturePackage
    Assert-SetFailure { & $cpuDownloader -Destination runtime } 'package member runtimes/win-x64/native/onnxruntime_providers_shared.dll SHA-256 mismatch: .*actual [0-9a-f]{64}' "CPU NuGet rejects a member hash mismatch"
    Assert-CpuFixtureTree "CPU member hash mismatch preserves the destination"

    Write-Host "Runtime-set offline tests passed."
}
finally {
    $full = [IO.Path]::GetFullPath($testRoot)
    $prefix = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    if (-not $full.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) { throw "Unsafe test cleanup." }
    if (Test-Path -LiteralPath $full) { Remove-Item -LiteralPath $full -Recurse -Force }
}
