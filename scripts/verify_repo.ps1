[CmdletBinding()]
param(
    [ValidateSet("Debug", "Release", "RelWithDebInfo", "MinSizeRel")]
    [string]$BuildConfig = "RelWithDebInfo",

    [string]$BuildDir = "build_verify",

    [switch]$Clean,

    [switch]$SkipBuild,

    [switch]$SkipTests,

    [switch]$SkipFormat,

    [switch]$SkipPowerShell,

    [switch]$SkipScriptTests,

    [switch]$CI
)

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot "..")).Path
if ([System.IO.Path]::IsPathRooted($BuildDir)) {
    $buildPath = [System.IO.Path]::GetFullPath($BuildDir)
}
else {
    $buildPath = [System.IO.Path]::GetFullPath((Join-Path $repositoryRoot $BuildDir))
}

$rootWithSeparator = $repositoryRoot.TrimEnd('\', '/') + [System.IO.Path]::DirectorySeparatorChar
if (-not $buildPath.StartsWith($rootWithSeparator, [System.StringComparison]::OrdinalIgnoreCase) -or
    $buildPath -eq $repositoryRoot) {
    throw "BuildDir must resolve to a directory inside the repository and cannot be the repository root: $BuildDir"
}
if ((Split-Path -Leaf $buildPath) -notlike "build*") {
    throw "BuildDir must name a verification build directory beginning with 'build': $BuildDir"
}

$stageResults = New-Object System.Collections.Generic.List[object]

function Write-Heading {
    param([string]$Text)
    if ($CI) {
        Write-Host "::group::$Text"
    }
    else {
        Write-Host "`n==> $Text"
    }
}

function Close-Heading {
    if ($CI) {
        Write-Host "::endgroup::"
    }
}

function Invoke-VerificationStage {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Name,

        [Parameter(Mandatory = $true)]
        [scriptblock]$Action
    )

    Write-Heading $Name
    $stopwatch = [System.Diagnostics.Stopwatch]::StartNew()
    try {
        $global:LASTEXITCODE = 0
        & $Action
        if ($LASTEXITCODE -ne 0) {
            throw "Command exited with code $LASTEXITCODE."
        }
        $stageResults.Add([pscustomobject]@{ Name = $Name; Result = "PASS"; Detail = ""; Seconds = $stopwatch.Elapsed.TotalSeconds })
        return $true
    }
    catch {
        $stageResults.Add([pscustomobject]@{ Name = $Name; Result = "FAIL"; Detail = $_.Exception.Message; Seconds = $stopwatch.Elapsed.TotalSeconds })
        Write-Host "[FAIL] ${Name}: $($_.Exception.Message)"
        return $false
    }
    finally {
        $stopwatch.Stop()
        Close-Heading
    }
}

function Add-SkippedStage {
    param([string]$Name, [string]$Detail)
    $stageResults.Add([pscustomobject]@{ Name = $Name; Result = "SKIP"; Detail = $Detail; Seconds = 0.0 })
    Write-Host "$Name skipped: $Detail"
}

$formatScript = Join-Path $PSScriptRoot "check_format.ps1"
$powerShellSyntaxScript = Join-Path $PSScriptRoot "check_powershell_syntax.ps1"
$directMlAcquisitionTestScript = Join-Path $PSScriptRoot "test_onnxruntime_directml_acquisition.ps1"
$artifactIntegrityTestScript = Join-Path $PSScriptRoot "test_artifact_integrity.ps1"
$releaseNamingTestScript = Join-Path $PSScriptRoot "test_release_naming.ps1"
$packagePolicyTestScript = Join-Path $PSScriptRoot "test_package_policy.ps1"
$installerPolicyTestScript = Join-Path $PSScriptRoot "test_installer_policy.ps1"
$publishReleasePolicyTestScript = Join-Path $PSScriptRoot "test_publish_release_policy.ps1"
$cleanProjectShell = Join-Path $PSScriptRoot "start_clean_project_shell.ps1"
if (-not (Test-Path -LiteralPath $cleanProjectShell -PathType Leaf)) {
    throw "Clean project shell helper is missing: $cleanProjectShell"
}

function ConvertTo-PowerShellLiteral {
    param([Parameter(Mandatory = $true)][string]$Value)
    return "'" + $Value.Replace("'", "''") + "'"
}

function Invoke-CleanProjectCommand {
    param([Parameter(Mandatory = $true)][string]$Command)
    & $cleanProjectShell -Command $Command | Out-Host
    if ($LASTEXITCODE -ne 0) {
        throw "Clean project command exited with code $LASTEXITCODE."
    }
}

function New-CoreConfigureCommand {
    param(
        [Parameter(Mandatory = $true)][string]$RepositoryRoot,
        [Parameter(Mandatory = $true)][string]$BuildPath,
        [Parameter(Mandatory = $true)][string]$Configuration
    )

    return "& cmake -S $(ConvertTo-PowerShellLiteral $RepositoryRoot) " +
        "-B $(ConvertTo-PowerShellLiteral $BuildPath) " +
        "'-DBUILD_PLUGIN=OFF' '-DENABLE_TESTS=ON' '-DCMAKE_BUILD_TYPE=$Configuration'"
}

Push-Location -LiteralPath $repositoryRoot
try {
    $toolsAvailable = Invoke-VerificationStage -Name "Tool versions and compiler environment" -Action {
        Write-Host "PowerShell: $($PSVersionTable.PSVersion)"
        & cmake --version | Out-Host
        & ctest --version | Out-Host
        & $formatScript -VersionOnly | Out-Host
        Write-Host "C++ compiler: selected by CMake in a clean project shell"
    }

    if ($Clean) {
        [void](Invoke-VerificationStage -Name "Clean verification build directory" -Action {
            if (Test-Path -LiteralPath $buildPath) {
                Remove-Item -LiteralPath $buildPath -Recurse -Force
            }
        })
    }

    $configured = Invoke-VerificationStage -Name "Configure core tests" -Action {
        $configureCommand = New-CoreConfigureCommand -RepositoryRoot $repositoryRoot -BuildPath $buildPath -Configuration $BuildConfig
        Invoke-CleanProjectCommand -Command $configureCommand
    }

    $isMultiConfig = $false
    if ($configured) {
        $cachePath = Join-Path $buildPath "CMakeCache.txt"
        if (Test-Path -LiteralPath $cachePath -PathType Leaf) {
            $cache = Get-Content -LiteralPath $cachePath
            $isMultiConfig = $cache -match '^CMAKE_CONFIGURATION_TYPES:STRING='
            $compilerEntry = $cache | Where-Object { $_ -match '^CMAKE_CXX_COMPILER:FILEPATH=' } | Select-Object -First 1
            if ($null -ne $compilerEntry) {
                Write-Host "C++ compiler: $($compilerEntry.Substring($compilerEntry.IndexOf('=') + 1))"
            }
        }
    }

    $built = $false
    if ($SkipBuild) {
        Add-SkippedStage -Name "Build core tests" -Detail "-SkipBuild requested"
    }
    elseif (-not $configured) {
        Add-SkippedStage -Name "Build core tests" -Detail "configuration failed"
    }
    else {
        $built = Invoke-VerificationStage -Name "Build core tests" -Action {
            $buildCommand = "& cmake --build $(ConvertTo-PowerShellLiteral $buildPath) --parallel"
            if ($isMultiConfig) {
                $buildCommand += " --config $BuildConfig"
            }
            Invoke-CleanProjectCommand -Command $buildCommand
        }
    }

    if ($SkipTests) {
        Add-SkippedStage -Name "CTest" -Detail "-SkipTests requested"
    }
    elseif (-not $configured -or (-not $SkipBuild -and -not $built)) {
        Add-SkippedStage -Name "CTest" -Detail "configuration or build failed"
    }
    else {
        [void](Invoke-VerificationStage -Name "CTest" -Action {
            $ctestCommand = "& ctest --test-dir $(ConvertTo-PowerShellLiteral $buildPath) --output-on-failure"
            if ($isMultiConfig) {
                $ctestCommand += " -C $BuildConfig"
            }
            if ($CI) {
                $ctestCommand += " --output-junit $(ConvertTo-PowerShellLiteral (Join-Path $buildPath 'ctest-junit.xml'))"
            }
            Invoke-CleanProjectCommand -Command $ctestCommand
        })
    }

    if ($SkipFormat) {
        Add-SkippedStage -Name "C++ format" -Detail "-SkipFormat requested"
    }
    else {
        [void](Invoke-VerificationStage -Name "C++ format" -Action { & $formatScript | Out-Host })
    }

    if ($SkipPowerShell) {
        Add-SkippedStage -Name "PowerShell syntax" -Detail "-SkipPowerShell requested"
    }
    else {
        [void](Invoke-VerificationStage -Name "PowerShell syntax" -Action { & $powerShellSyntaxScript | Out-Host })
    }

    if ($SkipScriptTests) {
        Add-SkippedStage -Name "DirectML runtime acquisition" -Detail "-SkipScriptTests requested"
        Add-SkippedStage -Name "Artifact integrity" -Detail "-SkipScriptTests requested"
        Add-SkippedStage -Name "Release naming" -Detail "-SkipScriptTests requested"
        Add-SkippedStage -Name "Package policy" -Detail "-SkipScriptTests requested"
        Add-SkippedStage -Name "Installer policy" -Detail "-SkipScriptTests requested"
        Add-SkippedStage -Name "Publish-release policy" -Detail "-SkipScriptTests requested"
    }
    else {
        [void](Invoke-VerificationStage -Name "DirectML runtime acquisition" -Action { & $directMlAcquisitionTestScript | Out-Host })
        [void](Invoke-VerificationStage -Name "Artifact integrity" -Action { & $artifactIntegrityTestScript | Out-Host })
        [void](Invoke-VerificationStage -Name "Release naming" -Action { & $releaseNamingTestScript | Out-Host })
        [void](Invoke-VerificationStage -Name "Package policy" -Action { & $packagePolicyTestScript | Out-Host })
        [void](Invoke-VerificationStage -Name "Installer policy" -Action { & $installerPolicyTestScript | Out-Host })
        [void](Invoke-VerificationStage -Name "Publish-release policy" -Action { & $publishReleasePolicyTestScript | Out-Host })
    }
}
finally {
    Pop-Location
}

Write-Heading "Verification summary"
foreach ($stage in $stageResults) {
    $detail = if ([string]::IsNullOrWhiteSpace($stage.Detail)) { "" } else { " - $($stage.Detail)" }
    Write-Host ("[{0}] {1} ({2:N1}s){3}" -f $stage.Result, $stage.Name, $stage.Seconds, $detail)
}
Close-Heading

if (($stageResults | Where-Object { $_.Result -eq "FAIL" }).Count -gt 0) {
    exit 1
}
