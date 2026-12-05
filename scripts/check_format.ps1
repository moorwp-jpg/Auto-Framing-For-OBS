[CmdletBinding()]
param(
    [switch]$VersionOnly
)

$ErrorActionPreference = "Stop"

function Find-ClangFormat {
    if (-not [string]::IsNullOrWhiteSpace($env:CLANG_FORMAT) -and
        (Test-Path -LiteralPath $env:CLANG_FORMAT -PathType Leaf)) {
        return (Resolve-Path -LiteralPath $env:CLANG_FORMAT).Path
    }

    $command = Get-Command clang-format -CommandType Application -ErrorAction SilentlyContinue |
        Select-Object -First 1
    if ($null -ne $command) {
        return $command.Source
    }

    $candidates = @()
    if (-not [string]::IsNullOrWhiteSpace($env:ProgramFiles)) {
        $candidates += Join-Path $env:ProgramFiles "LLVM\bin\clang-format.exe"
        $visualStudioRoot = Join-Path $env:ProgramFiles "Microsoft Visual Studio"
        if (Test-Path -LiteralPath $visualStudioRoot -PathType Container) {
            $candidates += Get-ChildItem -LiteralPath $visualStudioRoot -Directory -ErrorAction SilentlyContinue |
                ForEach-Object {
                    Get-ChildItem -LiteralPath $_.FullName -Directory -ErrorAction SilentlyContinue |
                        ForEach-Object {
                            Join-Path $_.FullName "VC\Tools\Llvm\x64\bin\clang-format.exe"
                        }
                }
        }
    }

    foreach ($candidate in $candidates) {
        if (Test-Path -LiteralPath $candidate -PathType Leaf) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }

    throw "clang-format was not found. Install LLVM clang-format $(Get-Content -Raw (Join-Path $PSScriptRoot '..\.clang-format-version')).x or set CLANG_FORMAT to its executable."
}

$repositoryRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot "..")).Path
$versionFile = Join-Path $repositoryRoot ".clang-format-version"
if (-not (Test-Path -LiteralPath $versionFile -PathType Leaf)) {
    throw "Formatter version file is missing: $versionFile"
}
$expectedMajor = (Get-Content -Raw -LiteralPath $versionFile).Trim()
if ($expectedMajor -notmatch '^\d+$') {
    throw "Formatter version file must contain one numeric major version: $versionFile"
}

$clangFormat = Find-ClangFormat
$versionOutput = & $clangFormat --version
if ($LASTEXITCODE -ne 0) {
    throw "clang-format could not report its version: $clangFormat"
}
if ($versionOutput -notmatch 'version\s+(\d+)') {
    throw "Could not determine clang-format major version from: $versionOutput"
}
if ($Matches[1] -ne $expectedMajor) {
    throw "clang-format major version $($Matches[1]) does not match required version $expectedMajor. Use LLVM $expectedMajor.x or set CLANG_FORMAT."
}

Write-Host "clang-format: $versionOutput"
if ($VersionOnly) {
    return
}

$sourceDirectories = @("src", "tests") |
    ForEach-Object { Join-Path $repositoryRoot $_ } |
    Where-Object { Test-Path -LiteralPath $_ -PathType Container }
$extensions = @(".cpp", ".cc", ".cxx", ".hpp", ".h")
$excludedDirectoryNames = @("third_party", "out", "staging", "_staging", "generated", ".git", ".vs", ".cache")

$files = @(
    foreach ($sourceDirectory in $sourceDirectories) {
        Get-ChildItem -LiteralPath $sourceDirectory -Recurse -File | Where-Object {
            $relativePath = $_.FullName.Substring($repositoryRoot.Length).TrimStart('\', '/')
            $segments = $relativePath -split '[\\/]'
            $hasExcludedSegment = $false
            foreach ($segment in $segments) {
                if ($excludedDirectoryNames -contains $segment -or $segment -like 'build*') {
                    $hasExcludedSegment = $true
                    break
                }
            }
            -not $hasExcludedSegment -and $extensions -contains $_.Extension.ToLowerInvariant()
        }
    }
)

if ($files.Count -eq 0) {
    throw "No maintained C/C++ source files were found under src or tests."
}

& $clangFormat --dry-run --Werror --style=file @($files.FullName)
if ($LASTEXITCODE -ne 0) {
    throw "C++ formatting failed. The files above require formatting; run clang-format -i on the listed source files."
}

Write-Host "C++ formatting passed for $($files.Count) file(s)."
