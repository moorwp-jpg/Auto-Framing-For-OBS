[CmdletBinding()]
param()

$ErrorActionPreference = "Stop"

$projectRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot "..")).Path
$testParent = Join-Path $projectRoot "out/test"
$fixtureRoot = Join-Path $testParent ("package-policy-" + [guid]::NewGuid().ToString("N"))
foreach ($path in @((Join-Path $projectRoot "out"), $testParent)) {
    $item = Get-Item -LiteralPath $path -Force -ErrorAction SilentlyContinue
    if ($null -ne $item -and ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0) {
        throw "Refusing to create a package fixture through a reparse point: $path"
    }
}

$plugin = "obs-auto-framing"
$packageName = "$plugin-v0.3.0-windows-x64"
$pluginData = "data/obs-plugins/$plugin"
$packageScript = Join-Path $fixtureRoot "scripts/package_release.ps1"
$releaseRoot = Join-Path $fixtureRoot "out/release"
$cpuZip = Join-Path $releaseRoot "$packageName.zip"
$dmlZip = Join-Path $releaseRoot "$packageName-directml.zip"

function Write-FixtureFile([string]$Path, [string]$Content) {
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Path) | Out-Null
    Set-Content -LiteralPath $Path -Value $Content -Encoding utf8 -NoNewline
}

function New-FixtureMember([string]$Source, [string]$Path, [string]$Role) {
    @{
        path = $Path
        role = $Role
        size = (Get-Item -LiteralPath $Source).Length
        sha256 = (Get-FileHash -LiteralPath $Source).Hash.ToLowerInvariant()
    }
}

function New-FixtureArtifact([string]$Id, [string]$Version, [string]$Path, [object[]]$Members) {
    $fileName = Split-Path -Leaf $Path
    $artifact = @{
        id = $Id
        version = $Version
        url = "https://example.invalid/$fileName"
        fileName = $fileName
        size = (Get-Item -LiteralPath $Path).Length
        sha256 = (Get-FileHash -LiteralPath $Path).Hash.ToLowerInvariant()
        confirmation = @("orchestrator-prior")
    }
    if ($Members.Count) { $artifact.members = $Members }
    return $artifact
}

function Invoke-FixturePackage([string[]]$Arguments, [string]$Description, [string]$ExpectedError) {
    $PSNativeCommandUseErrorActionPreference = $false
    $output = & pwsh -NoProfile -NonInteractive -File $packageScript -BuildConfig RelWithDebInfo @Arguments 2>&1
    $code = $LASTEXITCODE
    # PowerShell can wrap a diagnostic and prefix each continuation with a pipe.
    $message = ($output | ForEach-Object {
        ("$_" -replace '\x1b\[[0-9;]*m', '') -replace '(?m)^\s*\|\s*', ''
    }) -join " "
    $message = $message -replace '\s+', ' '

    if ($ExpectedError) {
        if ($code -eq 0 -or $message -notmatch $ExpectedError) {
            throw "$Description expected failure matching '$ExpectedError'; exit $code; output: $message"
        }
    }
    elseif ($code -ne 0) {
        throw "$Description expected success; exit $code; output: $message"
    }

    Write-Host "PASS: $Description"
}

function Assert-PackageZip([string]$Path, [string[]]$ExpectedEntries, [hashtable]$Licenses) {
    $zip = [IO.Compression.ZipFile]::OpenRead($Path)
    try {
        $files = @($zip.Entries | Where-Object { $_.Name })
        $difference = @(Compare-Object $ExpectedEntries @($files.FullName) -CaseSensitive)
        if ($files.Count -ne $ExpectedEntries.Count -or $difference.Count) {
            throw "$(Split-Path -Leaf $Path) has unexpected entries: $($files.FullName -join ', ')"
        }
        foreach ($entryName in $Licenses.Keys) {
            $entry = $zip.GetEntry($entryName)
            $stream = $entry.Open()
            try {
                if ((Get-FileHash -InputStream $stream).Hash -cne (Get-FileHash -LiteralPath $Licenses[$entryName]).Hash) {
                    throw "License bytes differ for $entryName"
                }
            }
            finally { $stream.Dispose() }
        }
    }
    finally { $zip.Dispose() }

    $hash = (Get-FileHash -LiteralPath $Path).Hash.ToLowerInvariant()
    $expectedSidecar = "$hash *$(Split-Path -Leaf $Path)"
    $sidecar = [IO.File]::ReadAllBytes("$Path.sha256")
    if ([Convert]::ToHexString($sidecar) -cne [Convert]::ToHexString([Text.Encoding]::ASCII.GetBytes($expectedSidecar))) {
        throw "Unexpected checksum bytes for $(Split-Path -Leaf $Path)"
    }
    Write-Host "PASS: exact $($ExpectedEntries.Count)-entry layout, license bytes, and checksum for $(Split-Path -Leaf $Path)"
}

try {
    $scriptDir = Join-Path $fixtureRoot "scripts"
    New-Item -ItemType Directory -Path $scriptDir -Force | Out-Null
    foreach ($name in @("package_release.ps1", "release_naming_common.ps1", "artifact_integrity_common.ps1")) {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot $name) -Destination $scriptDir
    }

    $buildspec = @{ name = $plugin; version = "0.3.0" } | ConvertTo-Json
    Write-FixtureFile (Join-Path $fixtureRoot "buildspec.json") $buildspec

    $docs = @("README.md", "LICENSE", "SECURITY.md", "THIRD_PARTY_NOTICES.md", "docs/install.md", "docs/troubleshooting.md")
    foreach ($path in $docs + @("data/effects/crop.effect", "data/locale/en-US.ini", "data/models/yolox_tiny.onnx", "data/models/unpinned.onnx")) {
        Write-FixtureFile (Join-Path $fixtureRoot $path) "fixture $path"
    }

    $ortLicenses = @("LICENSE", "ThirdPartyNotices.txt")
    $dmlLicenses = @("directml/LICENSE.txt", "directml/LICENSE-CODE.txt", "directml/ThirdPartyNotices.txt")
    $cpuRuntime = Join-Path $fixtureRoot "runtime cpu"
    $dmlRuntime = Join-Path $fixtureRoot "runtime directml"
    $cpuDlls = @("onnxruntime.dll", "onnxruntime_providers_shared.dll")
    $dmlDlls = $cpuDlls + @("DirectML.dll")
    $cpuBuild = Join-Path $fixtureRoot "build-cpu"
    $dmlBuild = Join-Path $fixtureRoot "build-dml"

    foreach ($runtime in @(
        @{ root = $cpuRuntime; build = $cpuBuild; dlls = $cpuDlls; licenses = $ortLicenses },
        @{ root = $dmlRuntime; build = $dmlBuild; dlls = $dmlDlls; licenses = $ortLicenses + $dmlLicenses }
    )) {
        $bin = Join-Path $runtime.build "bin/RelWithDebInfo"
        Write-FixtureFile (Join-Path $bin "$plugin.dll") "plugin fixture"
        Write-FixtureFile (Join-Path $runtime.build "CMakeCache.txt") "ONNXRUNTIME_ROOT:PATH=$($runtime.root)"
        foreach ($name in $runtime.dlls) {
            $dll = Join-Path $runtime.root "lib/$name"
            $content = if ($name -eq "onnxruntime.dll") { "$($runtime.root) $name" } else { "runtime $name" }
            Write-FixtureFile $dll $content
            Copy-Item -LiteralPath $dll -Destination $bin
        }
        foreach ($name in $runtime.licenses) {
            Write-FixtureFile (Join-Path $runtime.root $name) "$(Split-Path -Leaf $runtime.root) $name"
        }
    }

    $cpuMembers = @(
        New-FixtureMember (Join-Path $cpuRuntime "lib/onnxruntime.dll") "lib/onnxruntime.dll" "onnxruntime-cpu"
        New-FixtureMember (Join-Path $cpuRuntime "lib/onnxruntime_providers_shared.dll") "lib/onnxruntime_providers_shared.dll" "onnxruntime-providers-shared"
    )
    $dmlOrtMember = New-FixtureMember (Join-Path $dmlRuntime "lib/onnxruntime.dll") "runtimes/win-x64/native/onnxruntime.dll" "onnxruntime-directml"
    $directMlMember = New-FixtureMember (Join-Path $dmlRuntime "lib/DirectML.dll") "bin/x64-win/DirectML.dll" "directml"
    $packageDir = Join-Path $fixtureRoot "artifact-fixtures"
    $cpuArchive = Join-Path $packageDir "onnxruntime-win-x64-1.24.4.zip"
    $dmlArchive = Join-Path $packageDir "Microsoft.ML.OnnxRuntime.DirectML.1.24.4.nupkg"
    $directMlArchive = Join-Path $packageDir "Microsoft.AI.DirectML.1.15.4.nupkg"
    foreach ($path in @($cpuArchive, $dmlArchive, $directMlArchive)) {
        Write-FixtureFile $path "archive fixture"
    }

    $dmlArtifact = New-FixtureArtifact "Microsoft.ML.OnnxRuntime.DirectML" "1.24.4" $dmlArchive @($dmlOrtMember)
    $dmlArtifact.directmlVersion = "1.15.4"
    $manifest = @(
        New-FixtureArtifact "onnxruntime-win-x64" "1.24.4" $cpuArchive $cpuMembers
        $dmlArtifact
        New-FixtureArtifact "Microsoft.AI.DirectML" "1.15.4" $directMlArchive @($directMlMember)
        New-FixtureArtifact "yolox_tiny" "fixture" (Join-Path $fixtureRoot "data/models/yolox_tiny.onnx") @()
    )
    Write-FixtureFile (Join-Path $scriptDir "artifact_manifest.json") (ConvertTo-Json -InputObject $manifest -Depth 6)

    $cpuArgs = @("-BuildDir", $cpuBuild)
    $dmlArgs = @("-BuildDir", $dmlBuild, "-IncludeDirectML")
    $cpuEntries = $docs + @(
        "obs-plugins/64bit/$plugin.dll",
        "obs-plugins/64bit/onnxruntime.dll",
        "$pluginData/effects/crop.effect",
        "$pluginData/locale/en-US.ini",
        "$pluginData/models/yolox_tiny.onnx"
    )
    $cpuLicenseEntries = @{}
    $dmlLicenseEntries = @{}
    foreach ($name in $ortLicenses) {
        $entry = "$pluginData/licenses/onnxruntime/$name"
        $cpuEntries += $entry
        $cpuLicenseEntries[$entry] = Join-Path $cpuRuntime $name
        $dmlLicenseEntries[$entry] = Join-Path $dmlRuntime $name
    }
    $dmlEntries = $cpuEntries + @("obs-plugins/64bit/DirectML.dll", "obs-plugins/64bit/onnxruntime_providers_shared.dll")
    foreach ($name in $dmlLicenses) {
        $entry = "$pluginData/licenses/$name"
        $dmlEntries += $entry
        $dmlLicenseEntries[$entry] = Join-Path $dmlRuntime $name
    }

    Invoke-FixturePackage $cpuArgs "CPU package"
    Assert-PackageZip $cpuZip $cpuEntries $cpuLicenseEntries
    Invoke-FixturePackage $dmlArgs "DirectML package"
    Assert-PackageZip $dmlZip $dmlEntries $dmlLicenseEntries
    Write-Host "PASS: exact layouts exclude the unpinned model and omit the provider DLL from CPU"

    $cpuZipHash = (Get-FileHash -LiteralPath $cpuZip).Hash
    $cpuSidecarHash = (Get-FileHash -LiteralPath "$cpuZip.sha256").Hash
    Invoke-FixturePackage ($cpuArgs + @("-IncludeDirectML")) "DirectML package from CPU build" 'DirectML runtime set DLL DirectML\.dll not found'
    Invoke-FixturePackage @("-BuildDir", $dmlBuild) "CPU package from DirectML build" 'runtime set unresolved or ambiguous.*role onnxruntime-cpu'
    if ((Get-FileHash -LiteralPath $cpuZip).Hash -cne $cpuZipHash -or
        (Get-FileHash -LiteralPath "$cpuZip.sha256").Hash -cne $cpuSidecarHash) {
        throw "The rejected build changed the existing CPU zip or sidecar."
    }
    Write-Host "PASS: existing CPU zip and sidecar preserved"

    $rootDll = Join-Path $cpuRuntime "lib/onnxruntime.dll"
    try {
        Write-FixtureFile $rootDll "different runtime"
        Invoke-FixturePackage $cpuArgs "Build DLL differs from runtime root" 'onnxruntime\.dll does not match the runtime root'
    }
    finally {
        Copy-Item -LiteralPath (Join-Path $cpuBuild "bin/RelWithDebInfo/onnxruntime.dll") -Destination $rootDll -Force
    }

    foreach ($where in @(
        @{ root = $cpuRuntime; paths = $ortLicenses; arguments = $cpuArgs },
        @{ root = $dmlRuntime; paths = $dmlLicenses; arguments = $dmlArgs }
    )) {
        foreach ($name in $where.paths) {
            $path = Join-Path $where.root $name
            $saved = [IO.File]::ReadAllBytes($path)
            try {
                Remove-Item -LiteralPath $path
                Invoke-FixturePackage $where.arguments "Missing runtime license $name" ("Runtime license " + [regex]::Escape($name) + " not found")
            }
            finally { [IO.File]::WriteAllBytes($path, $saved) }
        }
    }

    $cache = Join-Path $cpuBuild "CMakeCache.txt"
    $cacheContents = [IO.File]::ReadAllBytes($cache)
    try {
        Remove-Item -LiteralPath $cache
        Invoke-FixturePackage $cpuArgs "Missing CMake cache" 'CMakeCache\.txt not found'
        Write-FixtureFile $cache "UNRELATED:STRING=fixture"
        Invoke-FixturePackage $cpuArgs "Missing runtime root entry" 'must contain exactly one ONNXRUNTIME_ROOT entry'
        Write-FixtureFile $cache ("ONNXRUNTIME_ROOT:PATH=$cpuRuntime" + [Environment]::NewLine + "ONNXRUNTIME_ROOT:STRING=$cpuRuntime")
        Invoke-FixturePackage $cpuArgs "Duplicate runtime root entries" 'must contain exactly one ONNXRUNTIME_ROOT entry'
        Write-FixtureFile $cache "ONNXRUNTIME_ROOT:PATH=$(Join-Path $fixtureRoot absent)"
        Invoke-FixturePackage $cpuArgs "Missing runtime root directory" 'ONNXRUNTIME_ROOT directory not found'
    }
    finally { [IO.File]::WriteAllBytes($cache, $cacheContents) }

    $injections = [ordered]@{
        Pt = 'unexpected\.pt'
        NestedZip = 'unexpected\.zip'
        Pdb = 'unexpected\.pdb'
        UnexpectedModel = 'unexpected\.onnx'
        SourceFile = 'unexpected\.cpp'
    }
    foreach ($name in $injections.Keys) {
        Invoke-FixturePackage ($cpuArgs + @("-TestBlockedContent", $name)) "Blocked fixture $name" ("unexpected files entered the release staging area: .*" + $injections[$name])
    }
    Invoke-FixturePackage ($cpuArgs + @("-TestOmitTiny")) "Missing staged Tiny model" 'missing expected file: .*yolox_tiny\.onnx'

    $pluginFixture = Join-Path $cpuBuild "bin/RelWithDebInfo/$plugin.dll"
    $pluginFixtureBytes = [IO.File]::ReadAllBytes($pluginFixture)
    $cpuZipHash = (Get-FileHash -LiteralPath $cpuZip).Hash
    try {
        $pathCases = @(
            @{ name = "user profile path"; kind = "user profile path"; bytes = [Text.Encoding]::ASCII.GetBytes("plugin C:\Users\fixture\build\bin\RelWithDebInfo\$plugin.pdb") }
            @{ name = "UTF-16 user profile path"; kind = "user profile path"; bytes = [Text.Encoding]::Unicode.GetBytes("plugin d:/USERS/fixture/data/models") }
            @{ name = "UTF-16 path at an odd offset"; kind = "user profile path"; bytes = [byte[]](@([byte]0x41) + [Text.Encoding]::Unicode.GetBytes("C:\Users\fixture")) }
            @{ name = "project folder"; kind = "project folder"; bytes = [Text.Encoding]::ASCII.GetBytes("plugin " + $fixtureRoot.Replace('\', '/').ToUpperInvariant() + "/data/models") }
            @{ name = "build folder"; kind = "build folder"; bytes = [Text.Encoding]::ASCII.GetBytes("plugin " + $cpuBuild + "\bin\RelWithDebInfo\$plugin.pdb") }
        )
        foreach ($case in $pathCases) {
            [IO.File]::WriteAllBytes($pluginFixture, $case.bytes)
            Invoke-FixturePackage $cpuArgs "Plugin DLL with a $($case.name)" ("plugin DLL contains a local build path \(.*" + [regex]::Escape($case.kind))
        }
        if ((Get-FileHash -LiteralPath $cpuZip).Hash -cne $cpuZipHash) {
            throw "A rejected plugin DLL changed the existing CPU zip."
        }
        Write-Host "PASS: plugin DLLs with local build paths rejected; existing CPU zip preserved"

        [IO.File]::WriteAllBytes($pluginFixture, [Text.Encoding]::ASCII.GetBytes("plugin $plugin.pdb data/models C:relative"))
        Invoke-FixturePackage $cpuArgs "Plugin DLL with file names only"
    }
    finally { [IO.File]::WriteAllBytes($pluginFixture, $pluginFixtureBytes) }

    $expectedParameters = @("BuildConfig", "BuildDir", "OutputDir", "IncludeNano", "IncludeSmall", "IncludeDirectML", "NoChecksum", "TestBlockedContent", "TestOmitTiny")
    $common = [System.Management.Automation.PSCmdlet]::CommonParameters + [System.Management.Automation.PSCmdlet]::OptionalCommonParameters
    $parameters = @((Get-Command $packageScript).Parameters.Keys | Where-Object { $_ -notin $common })
    if (Compare-Object $expectedParameters $parameters -CaseSensitive) {
        throw "Unexpected packaging parameter set: $($parameters -join ', ')"
    }
    Write-Host "PASS: exact packaging parameter set"
}
finally {
    $resolvedFixture = [IO.Path]::GetFullPath($fixtureRoot)
    $testPrefix = [IO.Path]::GetFullPath($testParent).TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    if (-not $resolvedFixture.StartsWith($testPrefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Test cleanup must remain under out/test."
    }
    if (Test-Path -LiteralPath $resolvedFixture) {
        Remove-Item -LiteralPath $resolvedFixture -Recurse -Force
    }
}

$global:LASTEXITCODE = 0
Write-Host "Public package policy tests passed."
