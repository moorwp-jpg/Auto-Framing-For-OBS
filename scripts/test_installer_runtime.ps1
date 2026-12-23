#Requires -Version 7.0
[CmdletBinding()]
param(
    [string]$ReleaseDir = "out/release",
    [string]$ObsPortableZip = "out/tools/OBS-Studio-32.2.2-Windows-x64.zip",
    [string]$PreviousReleaseDir = "out/tools",
    [string]$WorkRoot = "out/installer-runtime-tests",
    [ValidateRange(10, 600)][int]$ProcessTimeoutSeconds = 120,
    [string]$ResultPath
)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "installer_policy.ps1")
. (Join-Path $PSScriptRoot "release_naming_common.ps1")

$repoRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot "..")).Path
$pluginData = 'data\obs-plugins\obs-auto-framing'
$installerDir = "$pluginData\installer"
$marker = "unrelated-runtime-marker.txt"
$obsRelative = "bin\64bit\obs64.exe"
$obsDigest = "4d6e40e3ab155f56b30de517380566a206d74b63cdf5ad49aa596924768f97e1"
$uninstallKey = 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\{6E0D52B7-3F4C-4B5F-8F0A-8A1EA8E43E46}_is1'
$runtimeFiles = @("obs-auto-framing.dll", "onnxruntime.dll", "DirectML.dll", "onnxruntime_providers_shared.dll")

function ConvertTo-RepoPath([string]$Path) {
    [IO.Path]::GetFullPath($Path, $repoRoot)
}

function Assert-SafeWorkRoot([string]$Path) {
    $outRoot = ConvertTo-RepoPath "out"
    $full = ConvertTo-RepoPath $Path
    if (-not $full.StartsWith($outRoot + '\', [StringComparison]::OrdinalIgnoreCase)) {
        throw "Runtime-test work root must be a child of the repository out directory: $full"
    }
    $ancestor = $full
    while ($true) {
        $item = Get-Item -LiteralPath $ancestor -Force -ErrorAction SilentlyContinue
        if ($null -ne $item -and ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0) {
            throw "Runtime-test work root traverses a reparse point: $ancestor"
        }
        if ($ancestor -ieq $outRoot) { break }
        $ancestor = [IO.Path]::GetDirectoryName($ancestor)
    }
    return $full
}

function Assert-ObsStopped {
    if (Get-Process -Name obs64 -ErrorAction SilentlyContinue) {
        throw "NEEDS_USER_NORMAL_CLOSE: OBS Studio is running."
    }
}

function Get-UninstallRegistration {
    foreach ($hive in "CurrentUser", "LocalMachine") {
        foreach ($view in "Registry64", "Registry32") {
            $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey($hive, $view)
            try {
                $key = $base.OpenSubKey($uninstallKey, $false)
                if ($null -eq $key) { continue }
                try {
                    [pscustomobject]@{
                        Hive = $hive
                        View = $view
                        Path = $key.GetValue("Inno Setup: App Path")
                        Name = $key.GetValue("DisplayName")
                        Version = $key.GetValue("DisplayVersion")
                    }
                }
                finally { $key.Dispose() }
            }
            finally { $base.Dispose() }
        }
    }
}

function Get-FileDigest([string]$Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Get-BytesDigest([byte[]]$Bytes) {
    $stream = [IO.MemoryStream]::new($Bytes)
    try { (Get-FileHash -InputStream $stream -Algorithm SHA256).Hash.ToLowerInvariant() }
    finally { $stream.Dispose() }
}

function Test-PayloadPath([string]$RelativePath) {
    if ($RelativePath.StartsWith("$pluginData\", [StringComparison]::OrdinalIgnoreCase)) {
        return -not $RelativePath.StartsWith("$installerDir\", [StringComparison]::OrdinalIgnoreCase)
    }
    return $RelativePath -match '^obs-plugins\\64bit\\([^\\]+)$' -and $Matches[1] -in $runtimeFiles
}

function Get-ZipPayload([string]$Path) {
    $payload = @{}
    $zip = [IO.Compression.ZipFile]::OpenRead($Path)
    try {
        foreach ($entry in $zip.Entries) {
            $relative = $entry.FullName.Replace('/', '\')
            if ($relative.EndsWith('\') -or -not (Test-PayloadPath $relative)) { continue }
            $stream = $entry.Open()
            try { $payload[$relative] = (Get-FileHash -InputStream $stream).Hash.ToLowerInvariant() }
            finally { $stream.Dispose() }
        }
    }
    finally { $zip.Dispose() }
    return $payload
}

function Read-OwnershipManifest([string]$Text) {
    if ([string]::IsNullOrEmpty($Text)) { return $null }
    $sections = [ordered]@{}
    $section = $null
    foreach ($line in $Text -split '\r?\n') {
        if (-not $line.Trim()) { continue }
        if ($line -match '^\[([^\]]+)\]$') {
            if ($sections.Contains($Matches[1])) { throw "Duplicate manifest section: $line" }
            $section = [ordered]@{}
            $sections[$Matches[1]] = $section
        }
        elseif ($null -eq $section -or $line -notmatch '^([^=]+)=(.*)$' -or $section.Contains($Matches[1])) {
            throw "Invalid manifest field: $line"
        }
        else { $section[$Matches[1]] = $Matches[2] }
    }
    $files = @(for ($index = 0; $index -lt $sections.Count - 1; $index++) {
        if (-not $sections.Contains("File.$index")) { throw "Missing manifest section File.$index." }
        $sections["File.$index"]
    })
    return [pscustomobject]@{ Metadata = $sections.Metadata; Files = $files }
}

function Get-AfterStep([string]$Root, [bool]$Invalid) {
    $payload = [ordered]@{}
    $dataRoot = Join-Path $Root $pluginData
    $installerRoot = Join-Path $Root $installerDir
    $pluginPath = Join-Path $Root "obs-plugins\64bit"
    $files = @(
        if (Test-Path -LiteralPath $pluginPath) {
            Get-ChildItem -LiteralPath $pluginPath -File -Force | Where-Object { $_.Name -in $runtimeFiles }
        }
        if (Test-Path -LiteralPath $dataRoot) {
            Get-ChildItem -LiteralPath $dataRoot -Recurse -File -Force | Where-Object {
                -not $_.FullName.StartsWith($installerRoot + '\', [StringComparison]::OrdinalIgnoreCase)
            }
        }
    )
    foreach ($file in $files | Sort-Object FullName) {
        $payload[[IO.Path]::GetRelativePath($Root, $file.FullName)] = Get-FileDigest $file.FullName
    }
    $dirs = @(if (Test-Path -LiteralPath $dataRoot) {
        Get-ChildItem -LiteralPath $dataRoot -Directory -Recurse -Force | Sort-Object FullName | Where-Object {
            -not $_.FullName.StartsWith($installerRoot + '\', [StringComparison]::OrdinalIgnoreCase)
        } | ForEach-Object { [IO.Path]::GetRelativePath($Root, $_.FullName) }
    })
    $installerFiles = @(if (Test-Path -LiteralPath $installerRoot) {
        Get-ChildItem -LiteralPath $installerRoot -File -Force | Sort-Object Name | ForEach-Object Name
    })
    $manifestText = if ("install-manifest.ini" -in $installerFiles) {
        Get-Content -Raw -LiteralPath (Join-Path $installerRoot "install-manifest.ini")
    }
    $registered = Get-UninstallRegistration | Where-Object Hive -CEQ "CurrentUser" | Select-Object -First 1
    $obsIntact = if (-not $Invalid) {
        (Test-ObsInstallationRoot -ObsRoot $Root) -and
            (Get-FileDigest (Join-Path $Root $obsRelative)) -ceq $results.obs64SHA256 -and
            (Get-Content -Raw -LiteralPath (Join-Path $Root $marker)) -ceq "must remain"
    }
    return [ordered]@{
        payload = $payload; dirs = $dirs; installerFiles = $installerFiles; manifestText = $manifestText
        uninstallDisplayName = $registered.Name; displayVersion = $registered.Version; obsIntact = $obsIntact
        installerFolderExists = Test-Path -LiteralPath $installerRoot -PathType Container
        pluginDataFolderExists = Test-Path -LiteralPath $dataRoot -PathType Container
    }
}

function Assert-Map($Actual, $Expected, [string]$Label, [switch]$CanonicalRoot, [switch]$IgnoreKeyCase) {
    if ($Actual.Count -ne $Expected.Count) { throw "$Label has $($Actual.Count) entries; expected $($Expected.Count)." }
    foreach ($key in $Expected.Keys) {
        $actualValue = $Actual[$key]
        $expectedValue = $Expected[$key]
        if ($CanonicalRoot -and $key -ceq "ObsRoot" -and ([string]$actualValue).TrimEnd('\') -ieq $expectedValue.TrimEnd('\')) {
            continue
        }
        $keyMissing = if ($IgnoreKeyCase) { $key -notin $Actual.Keys } else { $key -cnotin $Actual.Keys }
        if ($keyMissing -or $actualValue -cne $expectedValue) {
            throw "$Label differs for '$key'."
        }
    }
}

function Assert-ManifestMatch($Actual, $Expected, [string]$Label) {
    if ($null -eq $Actual -or $Actual.Files.Count -ne $Expected.Files.Count) {
        throw "$Label has a missing manifest or different file count."
    }
    $metadata = @{}
    foreach ($field in $Expected.Metadata.PSObject.Properties) { $metadata[$field.Name] = $field.Value }
    Assert-Map $Actual.Metadata $metadata "$Label manifest metadata" -CanonicalRoot
    for ($index = 0; $index -lt $Actual.Files.Count; $index++) {
        $record = @{}
        foreach ($field in $Expected.Files[$index].PSObject.Properties) { $record[$field.Name] = $field.Value }
        Assert-Map $Actual.Files[$index] $record "$Label File.$index"
    }
}

function Invoke-RuntimeProcess([string]$Exe, [string[]]$Arguments, [string]$LogPath) {
    Assert-ObsStopped
    $process = Start-Process -FilePath $Exe -ArgumentList $Arguments -PassThru -WindowStyle Hidden
    try {
        $clock = [Diagnostics.Stopwatch]::StartNew()
        do {
            $exited = $process.WaitForExit(250)
            Assert-ObsStopped
            if (-not $exited -and $clock.Elapsed.TotalSeconds -ge $ProcessTimeoutSeconds) {
                throw "Installer or uninstaller exceeded the $ProcessTimeoutSeconds-second timeout. Log: $LogPath"
            }
        } until ($exited)
        return $process.ExitCode
    }
    finally { $process.Dispose() }
}

function Assert-ContentFolders([Collections.IDictionary]$After) {
    foreach ($dir in $After.dirs) {
        if ($dir -notmatch '^data\\obs-plugins\\obs-auto-framing\\(?:docs|effects|locale|models|licenses(?:\\(?:onnxruntime|directml))?)$') {
            continue
        }
        $prefix = $dir + '\'
        if (-not @($After.payload.Keys | Where-Object { $_.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase) }).Count) {
            throw "Empty payload folder remains: $dir"
        }
    }
}

function Wait-UninstallSecondPhase([string]$LogPath, [string]$Label) {
    # The uninstaller's first process exits before its second phase deletes unins000.exe and the folders that Inno
    # Setup recorded. The second phase writes "Log closed." last, so wait for that line before reading the root.
    $clock = [Diagnostics.Stopwatch]::StartNew()
    while ($true) {
        $lastLine = $null
        try {
            $stream = [IO.File]::Open($LogPath, [IO.FileMode]::Open, [IO.FileAccess]::Read,
                [IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete)
            $reader = [IO.StreamReader]::new($stream)
            try { $lastLine = @($reader.ReadToEnd() -split '\r?\n' | Where-Object { $_.Trim() }) | Select-Object -Last 1 }
            finally { $reader.Dispose() }
        }
        catch [IO.IOException] { }
        if ($lastLine -and $lastLine.TrimEnd().EndsWith("Log closed.", [StringComparison]::Ordinal)) {
            return [Math]::Round($clock.Elapsed.TotalSeconds, 3)
        }
        Assert-ObsStopped
        if ($clock.Elapsed.TotalSeconds -ge $ProcessTimeoutSeconds) {
            throw "$Label uninstaller did not finish within $ProcessTimeoutSeconds seconds after its first process exited. Log: $LogPath"
        }
        Start-Sleep -Milliseconds 100
    }
}

function Assert-UninstallFolders([Collections.IDictionary]$After, [string]$Label) {
    # The installer folder remains only with a preserved installation record, and the plugin data folder only when
    # that record or another file remains in it.
    $recordKept = $null -ne $After.manifestText
    $prefix = $pluginData + '\'
    $filesKept = [bool]@($After.payload.Keys | Where-Object { $_.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase) }).Count
    if ($After.installerFolderExists -ne $recordKept -or
        ($recordKept -and ($After.installerFiles -join "|") -cne "install-manifest.ini")) {
        throw "$Label left the installer folder in an unexpected state: exists $($After.installerFolderExists), files [$($After.installerFiles -join ', ')]."
    }
    if ($After.pluginDataFolderExists -ne ($recordKept -or $filesKept)) {
        throw "$Label left the plugin data folder in an unexpected state: exists $($After.pluginDataFolderExists), files kept $filesKept."
    }
}

function Assert-LogLine([string]$Path, [string]$Prefix, [string]$Suffix = "") {
    $match = Get-Content -LiteralPath $Path | Where-Object {
        $_.Contains($Prefix, [StringComparison]::Ordinal) -and $_.TrimEnd().EndsWith($Suffix, [StringComparison]::OrdinalIgnoreCase)
    } | Select-Object -First 1
    if (-not $match) { throw "Log $Path lacks '$Prefix$Suffix'." }
}

function Invoke-MatrixStep($Step, $Scenario, [int]$Index, [Collections.IDictionary]$Before) {
    $root = $Scenario.root
    $invalid = $Scenario.id -ceq "R08"
    $action = $Step.action
    $label = "$($Scenario.id) step $Index $action"
    $observation = [ordered]@{
        action = $action; target = $Step.target; omitDir = $Step.omitDir; expectSuccess = $Step.expectSuccess
        exitCode = $null; log = $null; secondPhaseComplete = $null; secondPhaseSeconds = $null; after = $null
    }
    $Scenario.steps.Add($observation)
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $expected = @{}
    foreach ($key in $Before.payload.Keys) { $expected[$key] = $Before.payload[$key] }
    $expectedManifestText = $Before.manifestText
    $expectedManifest = $null
    $preservedLogs = [Collections.Generic.List[object]]::new()
    $checkDirs = $false
    $legacy = $false
    $published = $false
    $edition = $null

    try {
        Assert-ObsStopped
        switch -Regex ($action) {
            '^seed-zip-' {
                $zip = $seedArchives[$action]
                foreach ($entry in (Get-ZipPayload $zip).GetEnumerator()) {
                    $expected[$entry.Key] = $entry.Value
                }
                Expand-Archive -LiteralPath $zip -DestinationPath $root -Force
            }
            '^seed-shared-directml-runtime$' {
                foreach ($item in $states[2].Records | Where-Object Id -In @("runtime", "directml-runtime", "onnxruntime-providers-shared")) {
                    $target = Resolve-InstallerTargetPath $root $item.RelativePath
                    Copy-Item -LiteralPath (Join-Path $staging.directml $item.StagingPath) -Destination $target
                    $expected[$item.RelativePath] = $item.InstalledHash
                }
            }
            '^write-unknown-plugin$' {
                $relative = "obs-plugins\64bit\obs-auto-framing.dll"
                $text = [Text.Encoding]::ASCII.GetBytes("arbitrary DLL fixture")
                [IO.File]::WriteAllBytes((Resolve-InstallerTargetPath $root $relative), $text)
                $expected[$relative] = Get-BytesDigest $text
            }
            '^write-user-file$' {
                $relative = "$pluginData\user-notes.txt"
                $bytes = [Text.Encoding]::ASCII.GetBytes("notes kept by the user")
                [IO.File]::WriteAllBytes((Resolve-InstallerTargetPath $root $relative), $bytes)
                $expected[$relative] = Get-BytesDigest $bytes
            }
            '^modify-file$' {
                $target = Resolve-InstallerTargetPath $root $Step.target
                $extra = [Text.Encoding]::ASCII.GetBytes("modified")
                $priorBytes = [IO.File]::ReadAllBytes($target)
                $bytes = [byte[]]($priorBytes + $extra)
                [IO.File]::WriteAllBytes($target, $bytes)
                $expected[$Step.target] = Get-BytesDigest $bytes
            }
            '^manifest-' {
                $path = Join-Path $root "$installerDir\install-manifest.ini"
                $expectedManifestText = switch ($action) {
                    "manifest-set-incomplete" { $Before.manifestText.Replace("Complete=true", "Complete=false") }
                    "manifest-tamper-path" { $Before.manifestText.Replace("RelativePath=obs-plugins\64bit\obs-auto-framing.dll", "RelativePath=bin\64bit\obs64.exe") }
                }
                if ($expectedManifestText -ceq $Before.manifestText) { throw "$label did not modify the manifest." }
                [IO.File]::WriteAllText($path, $expectedManifestText, [Text.Encoding]::ASCII)
            }
            '^(install-|uninstall$)' {
                $observation.log = "{0}-{1:d2}-{2}.log" -f $Scenario.id, $Index, $action
                $logPath = Join-Path $logDir $observation.log
                $args = @("/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", ('/LOG="' + $logPath + '"'))
                $registrations = @(Get-UninstallRegistration)
                if (@($registrations | Where-Object Hive -CEQ "LocalMachine").Count -or
                    @($registrations | Where-Object { -not $_.Path -or $_.Path.TrimEnd('\') -ine $root.TrimEnd('\') }).Count) {
                    throw "$label cannot run with an uninstall registration outside its current-user portable root."
                }
                if ($Step.omitDir -and -not @($registrations | Where-Object Hive -CEQ "CurrentUser").Count) {
                    throw "$label has no remembered current-user portable root."
                }

                $prior = Read-OwnershipManifest $Before.manifestText
                if ($action -ceq "uninstall") {
                    $uninstallers = @(Get-ChildItem -LiteralPath (Join-Path $root $installerDir) -Filter "unins*.exe" -File)
                    if ($uninstallers.Count -ne 1) { throw "$label requires exactly one uninstaller." }
                    $exe = $uninstallers[0].FullName
                    $legacy = $prior.Metadata.SchemaVersion -ceq "1"
                    $published = $prior.Metadata.InstalledVersion -cne $spec.version
                    if ($published) {
                        # The earlier release's own uninstaller runs here, and it accepts its own record.
                        $validation = Test-InstallerOwnershipManifest -Manifest $prior -States $states -ObsRoot $root
                        if (-not $validation.Valid) { throw "$label published manifest invalid: $($validation.Reason)" }
                        $removals = @(foreach ($record in $validation.Records) {
                            $path = Resolve-InstallerTargetPath $root $record.RelativePath
                            [pscustomobject]@{ Action = Get-InstallerRemovalAction $record $path; Path = $path }
                        })
                    }
                    else {
                        $removals = @(Get-InstallerUninstallPlan -ObsRoot $root -States $states -Manifest $prior)
                    }
                    $invalidManifest = $removals.Count -eq 1 -and $removals[0].Action -ceq "PreserveInvalidManifest"
                    if ($invalidManifest) {
                        $preservedLogs.Add(@("Preserved all payload files: $($removals[0].Reason).", ""))
                    }
                    else {
                        foreach ($entry in $removals) {
                            $relative = [IO.Path]::GetRelativePath($root, $entry.Path)
                            if ($entry.Action -ceq "RemoveOwned") { $expected.Remove($relative) }
                            elseif ($entry.Action -ceq "PreserveModified") {
                                $preservedLogs.Add(@("Preserved installer payload modified after installation: ", $relative))
                            }
                            elseif ($entry.Action -ceq "PreservePreExisting") {
                                $preservedLogs.Add(@("Preserved pre-existing payload: ", $relative))
                            }
                        }
                        $expectedManifestText = $null
                        $checkDirs = -not $legacy
                    }
                }
                else {
                    $args += "/CURRENTUSER"
                    if (-not $Step.omitDir) { $args += ('/DIR="' + $root + '"') }
                    $edition = $action.Substring("install-".Length)
                    $exe = $executables[$edition]
                    $published = $edition.StartsWith("v", [StringComparison]::Ordinal)
                    $state = $installerStates[$edition]
                    $planError = $null
                    try {
                        if ($invalid) { throw "Invalid OBS root." }
                        $plan = @(Get-InstallerPreflightPlan -ObsRoot $root -Policy $state.Records -States $states -ExistingManifest $prior)
                    }
                    catch { $planError = $_.Exception.Message }
                    if ($Step.expectSuccess -eq [bool]$planError) {
                        throw "$label disagrees with the ownership preflight model. $planError"
                    }
                    if ($Step.expectSuccess) {
                        foreach ($item in $state.Records) { $expected[$item.RelativePath] = $item.InstalledHash }
                        foreach ($orphan in @(Get-InstallerOrphanPlan -ObsRoot $root -Policy $state.Records -States $states -Manifest $prior)) {
                            $relative = [IO.Path]::GetRelativePath($root, $orphan.Path)
                            if ($orphan.Action -ceq "RemoveOwned") { $expected.Remove($relative) }
                            $prefix = switch ($orphan.Action) {
                                "RemoveOwned" { "Removed replaced-edition file: " }
                                "PreservePreExisting" { "Preserved replaced-edition file not created by setup: " }
                                "PreserveModified" { "Preserved replaced-edition file modified after installation: " }
                                "Absent" { "Replaced-edition file already absent: " }
                            }
                            if ($prefix) { $preservedLogs.Add(@($prefix, $relative)) }
                        }
                        $expectedManifest = New-InstallerOwnershipManifest -ObsRoot $root -State $state -Plan $plan
                        $checkDirs = $edition -ceq "cpu"
                    }
                }
                $observation.exitCode = Invoke-RuntimeProcess -Exe $exe -Arguments $args -LogPath $logPath
                if ($action -ceq "uninstall") {
                    $observation.secondPhaseSeconds = Wait-UninstallSecondPhase -LogPath $logPath -Label $label
                    $observation.secondPhaseComplete = $true
                }
            }
            default { throw "Unknown runtime test step: $action" }
        }

        Assert-ObsStopped
        $after = Get-AfterStep $root $invalid
        $observation.after = $after
        if ($null -ne $Step.expectSuccess -and (($observation.exitCode -eq 0) -ne $Step.expectSuccess)) {
            throw "$label expected success=$($Step.expectSuccess); exit $($observation.exitCode). Log: $($observation.log)"
        }
        try { Assert-Map $after.payload $expected "$label payload" -IgnoreKeyCase }
        catch {
            if ($published -and $edition) {
                throw "DESIGN_ERROR: the published $edition installer did not produce the pinned payload. $($_.Exception.Message)"
            }
            throw
        }
        if ($null -eq $expectedManifest) {
            if ($after.manifestText -cne $expectedManifestText) { throw "$label changed the expected ownership manifest." }
        }
        else {
            try {
                Assert-ManifestMatch (Read-OwnershipManifest $after.manifestText) $expectedManifest $label
            }
            catch {
                if ($published -and $edition) {
                    throw "DESIGN_ERROR: the published $edition installer did not produce the pinned state. $($_.Exception.Message)"
                }
                throw
            }
        }

        if ($Step.expectSuccess -eq $false) {
            if (($Before | ConvertTo-Json -Depth 8 -Compress) -cne ($after | ConvertTo-Json -Depth 8 -Compress)) {
                throw "$label changed the portable root or its uninstall registration during refusal."
            }
        }
        elseif ($edition -in @("cpu", "directml")) {
            $name = if ($edition -ceq "cpu") { "Auto Framing For OBS" } else { "Auto Framing For OBS (DirectML)" }
            if ($after.uninstallDisplayName -cnotin @($name, "$name (Current user)") -or $after.displayVersion -cne $spec.version -or
                @($after.installerFiles | Where-Object { $_ -match '^unins\d{3}\.exe$' }).Count -ne 1) {
                throw "$label installed the wrong display identity or did not register exactly one uninstaller."
            }
        }

        if ($invalid) {
            if (@(Get-ChildItem -LiteralPath $root -Force -Recurse).Count) { throw "$label changed the invalid root." }
        }
        elseif (-not $after.obsIntact) {
            throw "$label changed OBS or the unrelated marker."
        }
        if ($checkDirs) { Assert-ContentFolders $after }
        if ($action -ceq "uninstall" -and -not $legacy) { Assert-UninstallFolders $after $label }
        foreach ($entry in $preservedLogs) { Assert-LogLine $logPath $entry[0] $entry[1] }
        if ($action -ceq "uninstall" -and @(Get-UninstallRegistration).Count) {
            throw "$label left an AppId uninstall entry."
        }
        return $after
    }
    finally {
        $observation.elapsedSeconds = [Math]::Round($timer.Elapsed.TotalSeconds, 3)
    }
}

function New-Step([string]$Action, $ExpectSuccess = $null, [bool]$OmitDir = $false, [string]$Target) {
    [pscustomobject]@{ action = $Action; expectSuccess = $ExpectSuccess; omitDir = $OmitDir; target = $(if ($Target) { $Target }) }
}

$matrix = @(
    @{ id = "S01"; slug = "clean cpu"; steps = @(
        New-Step "install-cpu" $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S02"; slug = "clean directml"; steps = @(
        New-Step "install-directml" $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S03"; slug = "repair cpu"; steps = @(
        New-Step "install-cpu" $true
        New-Step "install-cpu" $true -OmitDir $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S04"; slug = "repair directml"; steps = @(
        New-Step "install-directml" $true
        New-Step "install-directml" $true -OmitDir $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S05"; slug = "switch cpu to directml"; steps = @(
        New-Step "install-cpu" $true
        New-Step "install-directml" $true -OmitDir $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S06"; slug = "switch directml to cpu"; steps = @(
        New-Step "install-directml" $true
        New-Step "install-cpu" $true -OmitDir $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S07"; slug = "manual v0.1.1 to cpu"; steps = @(
        New-Step "seed-zip-v0.1.1"
        New-Step "install-cpu" $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S08"; slug = "manual v0.1.1 to directml"; steps = @(
        New-Step "seed-zip-v0.1.1"
        New-Step "install-directml" $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S09"; slug = "manual v0.2.0 to cpu"; steps = @(
        New-Step "seed-zip-v0.2.0"
        New-Step "install-cpu" $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S10"; slug = "manual v0.2.0 to directml"; steps = @(
        New-Step "seed-zip-v0.2.0"
        New-Step "install-directml" $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S11"; slug = "installer v0.2.0 to cpu"; steps = @(
        New-Step "install-v0.2.0" $true
        New-Step "install-cpu" $true -OmitDir $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S12"; slug = "installer v0.2.0 to directml"; steps = @(
        New-Step "install-v0.2.0" $true
        New-Step "install-directml" $true -OmitDir $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S13"; slug = "shared directml runtime"; steps = @(
        New-Step "seed-shared-directml-runtime"
        New-Step "install-directml" $true
        New-Step "install-cpu" $true -OmitDir $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S14"; slug = "user file kept"; steps = @(
        New-Step "install-cpu" $true
        New-Step "write-user-file"
        New-Step "uninstall" $true
    ) }
    @{ id = "S15"; slug = "installer v0.3.0 cpu to cpu"; steps = @(
        New-Step "install-v0.3.0-cpu" $true
        New-Step "install-cpu" $true -OmitDir $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S16"; slug = "installer v0.3.0 cpu to directml"; steps = @(
        New-Step "install-v0.3.0-cpu" $true
        New-Step "install-directml" $true -OmitDir $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S17"; slug = "installer v0.3.0 directml to directml"; steps = @(
        New-Step "install-v0.3.0-directml" $true
        New-Step "install-directml" $true -OmitDir $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S18"; slug = "installer v0.3.0 directml to cpu"; steps = @(
        New-Step "install-v0.3.0-directml" $true
        New-Step "install-cpu" $true -OmitDir $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S19"; slug = "manual v0.3.0 cpu to cpu"; steps = @(
        New-Step "seed-zip-v0.3.0-cpu"
        New-Step "install-cpu" $true
        New-Step "uninstall" $true
    ) }
    @{ id = "S20"; slug = "manual v0.3.0 directml to directml"; steps = @(
        New-Step "seed-zip-v0.3.0-directml"
        New-Step "install-directml" $true
        New-Step "uninstall" $true
    ) }
    @{ id = "R01"; slug = "unknown plugin"; steps = @(
        New-Step "write-unknown-plugin"
        New-Step "install-cpu" $false
    ) }
    @{ id = "R02"; slug = "modified v0.1.1 effect"; steps = @(
        New-Step "seed-zip-v0.1.1"
        New-Step "modify-file" -Target "$pluginData\effects\crop.effect"
        New-Step "install-directml" $false
    ) }
    @{ id = "R03"; slug = "modified owned file before switch"; steps = @(
        New-Step "install-cpu" $true
        New-Step "modify-file" -Target "$pluginData\locale\en-US.ini"
        New-Step "install-directml" $false -OmitDir $true
        New-Step "uninstall" $true
    ) }
    @{ id = "R04"; slug = "directml zip layout to cpu"; steps = @(
        New-Step "seed-zip-directml"
        New-Step "install-cpu" $false
    ) }
    @{ id = "R05"; slug = "modified v0.2.0 installation"; steps = @(
        New-Step "install-v0.2.0" $true
        New-Step "modify-file" -Target "$pluginData\effects\crop.effect"
        New-Step "install-cpu" $false -OmitDir $true
        New-Step "uninstall" $true
    ) }
    @{ id = "R06"; slug = "incomplete manifest"; steps = @(
        New-Step "install-cpu" $true
        New-Step "manifest-set-incomplete"
        New-Step "install-directml" $false -OmitDir $true
        New-Step "uninstall" $true
    ) }
    @{ id = "R07"; slug = "tampered manifest"; steps = @(
        New-Step "install-directml" $true
        New-Step "manifest-tamper-path"
        New-Step "uninstall" $true
    ) }
    @{ id = "R08"; slug = "invalid root"; steps = @(
        New-Step "install-cpu" $false
    ) }
    @{ id = "R09"; slug = "modified v0.3.0 installation"; steps = @(
        New-Step "install-v0.3.0-directml" $true
        New-Step "modify-file" -Target "$pluginData\locale\en-US.ini"
        New-Step "install-directml" $false -OmitDir $true
        New-Step "uninstall" $true
    ) }
    @{ id = "R10"; slug = "manual v0.3.0 directml to cpu"; steps = @(
        New-Step "seed-zip-v0.3.0-directml"
        New-Step "install-cpu" $false
    ) }
)

$results = [ordered]@{
    schema = 1; passed = $false; error = $null
    obsZip = $null; installers = [ordered]@{}; previousAssets = [ordered]@{}
    obs64SHA256 = $null; hkcuKeyAtStart = $null; hkcuKeyAtEnd = $null
    scenarios = [Collections.Generic.List[object]]::new()
}

try {
    Assert-ObsStopped
    $registrations = @(Get-UninstallRegistration)
    $results.hkcuKeyAtStart = [bool]($registrations | Where-Object Hive -CEQ "CurrentUser")
    if ($registrations.Count) { throw "The AppId already has a current-user or machine uninstall entry." }

    $workPath = Assert-SafeWorkRoot $WorkRoot
    $releasePath = ConvertTo-RepoPath $ReleaseDir
    $previousPath = ConvertTo-RepoPath $PreviousReleaseDir
    $spec = Get-Content -Raw -LiteralPath (Join-Path $repoRoot "buildspec.json") | ConvertFrom-Json
    $executables = @{}
    $packages = @{}
    $staging = @{}
    $policy = @{}
    foreach ($edition in "cpu", "directml") {
        $directml = $edition -ceq "directml"
        $params = @{ PluginName = $spec.name; Version = $spec.version; IncludeDirectML = $directml }
        $base = Get-ReleasePackageName @params
        $name = (Get-ReleaseInstallerBaseName @params) + ".exe"
        $exe = Join-Path $releasePath $name
        Assert-ReleaseChecksum -ArtifactPath $exe -ChecksumPath "$exe.sha256"
        $results.installers[$edition] = [ordered]@{ name = $name; sha256 = Get-FileDigest $exe }
        $executables[$edition] = $exe
        $packages[$edition] = Join-Path $releasePath "$base.zip"
        Assert-ReleaseChecksum -ArtifactPath $packages[$edition] -ChecksumPath "$($packages[$edition]).sha256"
        $staging[$edition] = Join-Path $releasePath "staging/$base"
        Assert-InstallerStaging -StagingRoot $staging[$edition] -Edition $edition
        Assert-StagingMatchesZip -StagingRoot $staging[$edition] -ZipPath $packages[$edition]
        $policy[$edition] = @(Get-ResolvedInstallerPayloadPolicy -StagingRoot $staging[$edition] -Edition $edition)
    }

    $obsPath = ConvertTo-RepoPath $ObsPortableZip
    $obsName = Split-Path -Leaf $obsPath
    $obsHash = Get-FileDigest $obsPath
    if ($obsName -cne "OBS-Studio-32.2.2-Windows-x64.zip" -or $obsHash -cne $obsDigest) {
        throw "The OBS portable ZIP does not match the pinned name and SHA-256."
    }
    $results.obsZip = [ordered]@{ name = $obsName; sha256 = $obsHash }

    $pins = Get-PreviousInstallerAssets
    $previousFiles = @{}
    foreach ($name in $pins.Keys) {
        $path = Join-Path $previousPath $name
        $results.previousAssets[$name] = Assert-PreviousInstallerAsset -Path $path -Pins $pins
        $previousFiles[$name] = $path
    }
    $executables["v0.2.0"] = $previousFiles["obs-auto-framing-v0.2.0-windows-x64-installer.exe"]
    $executables["v0.3.0-cpu"] = $previousFiles["obs-auto-framing-v0.3.0-windows-x64-installer.exe"]
    $executables["v0.3.0-directml"] = $previousFiles["obs-auto-framing-v0.3.0-windows-x64-directml-installer.exe"]
    $seedArchives = @{
        "seed-zip-v0.1.1" = $previousFiles["obs-auto-framing-v0.1.1-windows-x64.zip"]
        "seed-zip-v0.2.0" = $previousFiles["obs-auto-framing-v0.2.0-windows-x64.zip"]
        "seed-zip-v0.3.0-cpu" = $previousFiles["obs-auto-framing-v0.3.0-windows-x64.zip"]
        "seed-zip-v0.3.0-directml" = $previousFiles["obs-auto-framing-v0.3.0-windows-x64-directml.zip"]
        "seed-zip-directml" = $packages.directml
    }
    $states = @(Get-InstallerKnownStates -CpuPolicy $policy.cpu -DirectMLPolicy $policy.directml)
    $installerStates = @{
        "v0.2.0" = $states[0]; "cpu" = $states[1]; "directml" = $states[2]
        "v0.3.0-cpu" = $states[3]; "v0.3.0-directml" = $states[4]
    }

    Assert-ObsStopped
    if (@(Get-UninstallRegistration).Count) { throw "The AppId uninstall entry appeared before the matrix." }
    if (Test-Path -LiteralPath $workPath) { Remove-Item -LiteralPath $workPath -Recurse -Force }
    New-Item -ItemType Directory -Path $workPath | Out-Null
    $template = Join-Path $workPath "obs-template"
    $rootParent = Join-Path $workPath "roots"
    $logDir = Join-Path $workPath "logs"
    New-Item -ItemType Directory -Path $rootParent, $logDir | Out-Null
    Expand-Archive -LiteralPath $obsPath -DestinationPath $template
    if (-not (Test-ObsInstallationRoot -ObsRoot $template)) { throw "The OBS portable template is invalid." }
    $results.obs64SHA256 = Get-FileDigest (Join-Path $template $obsRelative)

    foreach ($definition in $matrix) {
        Assert-ObsStopped
        $root = Assert-SafeWorkRoot (Join-Path $rootParent "$($definition.id) $($definition.slug)")
        $invalid = $definition.id -ceq "R08"
        $scenario = [ordered]@{
            id = $definition.id; slug = $definition.slug; root = $root
            steps = [Collections.Generic.List[object]]::new(); passed = $false; elapsedSeconds = $null
        }
        $results.scenarios.Add($scenario)
        $watch = [Diagnostics.Stopwatch]::StartNew()
        try {
            if (@(Get-UninstallRegistration).Count) { throw "An AppId uninstall entry exists before $($definition.id)." }
            if ($invalid) {
                New-Item -ItemType Directory -Path $root | Out-Null
            }
            else {
                Copy-Item -LiteralPath $template -Destination $root -Recurse
                Set-Content -LiteralPath (Join-Path $root $marker) -Value "must remain" -NoNewline -Encoding Ascii
            }
            $before = Get-AfterStep $root $invalid
            if ($before.payload.Count -or $before.installerFiles.Count -or (-not $invalid -and -not $before.obsIntact)) {
                throw "The starting portable root for $($definition.id) is not clean and intact."
            }
            for ($index = 0; $index -lt $definition.steps.Count; $index++) {
                $before = Invoke-MatrixStep $definition.steps[$index] $scenario ($index + 1) $before
            }
            if (@(Get-UninstallRegistration).Count) { throw "$($definition.id) left an AppId uninstall entry." }
            Remove-Item -LiteralPath (Assert-SafeWorkRoot $root) -Recurse -Force
            $scenario.passed = $true
            Write-Host "$($scenario.id) $($scenario.slug) passed."
        }
        finally { $scenario.elapsedSeconds = [Math]::Round($watch.Elapsed.TotalSeconds, 3) }
    }

    foreach ($network in "\\server\share\obs-studio", "Z:\mapped-obs") {
        if (Test-InstallerRootLocationPolicy -ObsRoot $network -DriveType Network) {
            throw "Deterministic runtime policy accepted a network root."
        }
    }
    Assert-ObsStopped
    $registrations = @(Get-UninstallRegistration)
    $results.hkcuKeyAtEnd = [bool]($registrations | Where-Object Hive -CEQ "CurrentUser")
    if ($registrations.Count) { throw "An AppId uninstall entry remains after the matrix." }
    $results.passed = $true
    Write-Host "Installer runtime policy matrix passed."
}
catch {
    $results.error = $_.Exception.Message
    $results.hkcuKeyAtEnd = [bool](Get-UninstallRegistration | Where-Object Hive -CEQ "CurrentUser")
    throw
}
finally {
    if ($ResultPath) {
        $results | ConvertTo-Json -Depth 16 | Set-Content -LiteralPath (ConvertTo-RepoPath $ResultPath) -Encoding utf8
    }
}
