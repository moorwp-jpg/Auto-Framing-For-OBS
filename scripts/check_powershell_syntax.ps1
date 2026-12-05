[CmdletBinding()]
param()

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot "..")).Path
$excludedDirectoryNames = @(".git", ".vs", ".cache", "out", "third_party", "staging", "_staging", "generated")
$directories = New-Object System.Collections.Generic.Stack[string]
$directories.Push($repositoryRoot)
$scriptFiles = New-Object System.Collections.Generic.List[System.IO.FileInfo]

while ($directories.Count -gt 0) {
    $directory = $directories.Pop()
    foreach ($item in Get-ChildItem -LiteralPath $directory -Force) {
        if ($item.PSIsContainer) {
            if ($excludedDirectoryNames -contains $item.Name -or $item.Name -like "build*") {
                continue
            }
            $directories.Push($item.FullName)
            continue
        }

        if ($item.Extension -in ".ps1", ".psm1") {
            $scriptFiles.Add($item)
        }
    }
}

$parserErrors = New-Object System.Collections.Generic.List[object]
foreach ($scriptFile in $scriptFiles | Sort-Object FullName) {
    $tokens = $null
    $errors = $null
    [void][System.Management.Automation.Language.Parser]::ParseFile(
        $scriptFile.FullName,
        [ref]$tokens,
        [ref]$errors)

    foreach ($parserError in $errors) {
        $parserErrors.Add([pscustomobject]@{
            File = $scriptFile.FullName.Substring($repositoryRoot.Length).TrimStart('\', '/')
            Line = $parserError.Extent.StartLineNumber
            Column = $parserError.Extent.StartColumnNumber
            Message = $parserError.Message
        })
    }
}

if ($parserErrors.Count -gt 0) {
    foreach ($parseIssue in $parserErrors) {
        Write-Error ("{0}:{1}:{2}: {3}" -f $parseIssue.File, $parseIssue.Line, $parseIssue.Column, $parseIssue.Message)
    }
    throw "PowerShell syntax validation failed with $($parserErrors.Count) parser error(s)."
}

Write-Host "PowerShell syntax passed for $($scriptFiles.Count) maintained script(s)."
