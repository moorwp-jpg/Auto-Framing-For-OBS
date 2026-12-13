param(
    [ValidateSet("nano", "tiny", "s", "all")]
    [string]$Model = "tiny",

    [string]$DestinationDir = "data/models",

    [switch]$Force
)

$ErrorActionPreference = "Stop"

. (Join-Path $PSScriptRoot "artifact_integrity_common.ps1")

$repoRoot = Resolve-Path (Join-Path $PSScriptRoot "..")
$destinationDirPath = Join-Path $repoRoot $DestinationDir
$selectedModels = if ($Model -eq "all") { @("nano", "tiny", "s") } else { @($Model) }

foreach ($modelName in $selectedModels) {
    $artifact = Get-PinnedArtifact -Id "yolox-$modelName" -Version "0.1.1rc0"
    $destinationPath = Join-Path $destinationDirPath $artifact.fileName
    if ((Test-Path -LiteralPath $destinationPath) -and -not $Force) {
        # A mismatched existing model requires explicit replacement; never silently repair it.
        Assert-FileSha256 -Path $destinationPath -Expected $artifact.sha256 -Description $artifact.fileName
    }
    [void](Save-VerifiedArtifact -Artifact $artifact -DestinationPath $destinationPath)
    Write-Host "$($artifact.fileName) installed and verified at $destinationPath"
}
