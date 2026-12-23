# v0.3.1 Preview release layout

`<ObsRoot>` is a local OBS Studio Windows x64 installation, local portable folder, or prepared local runtime folder
containing `bin\64bit\obs64.exe`. UNC paths and mapped network drives are not supported.

## Editions and names

| Edition | Build | Package name |
| --- | --- | --- |
| CPU | default `third_party/onnxruntime` runtime (NuGet `Microsoft.ML.OnnxRuntime` 1.24.4) | `obs-auto-framing-v0.3.1-windows-x64` |
| DirectML | runtime staged by `download_onnxruntime_directml.ps1` (ONNX Runtime DirectML 1.24.4, DirectML 1.15.4) | `obs-auto-framing-v0.3.1-windows-x64-directml` |

`buildspec.json` supplies the name and version. Installer names append `-installer`.

## Validated staging and ZIPs

`scripts\package_release.ps1` builds an explicit staging folder for each package under
`out\release\staging\<package name>` and packs it into `out\release\<package name>.zip`. It reads the ONNX Runtime
folder from the build directory's `CMakeCache.txt` and requires the runtime DLLs in the build output to equal that
folder's files and their pins. It copies the runtime DLLs only from the build output.

CPU package (13 files):

```text
obs-plugins\64bit\obs-auto-framing.dll
obs-plugins\64bit\onnxruntime.dll
data\obs-plugins\obs-auto-framing\effects\crop.effect
data\obs-plugins\obs-auto-framing\locale\en-US.ini
data\obs-plugins\obs-auto-framing\models\yolox_tiny.onnx
data\obs-plugins\obs-auto-framing\licenses\onnxruntime\LICENSE
data\obs-plugins\obs-auto-framing\licenses\onnxruntime\ThirdPartyNotices.txt
docs\install.md
docs\troubleshooting.md
LICENSE
README.md
SECURITY.md
THIRD_PARTY_NOTICES.md
```

The DirectML package (18 files, `-IncludeDirectML` from a DirectML build) has the same files, with the DirectML build of
`onnxruntime.dll`, plus:

```text
obs-plugins\64bit\DirectML.dll
obs-plugins\64bit\onnxruntime_providers_shared.dll
data\obs-plugins\obs-auto-framing\licenses\directml\LICENSE.txt
data\obs-plugins\obs-auto-framing\licenses\directml\LICENSE-CODE.txt
data\obs-plugins\obs-auto-framing\licenses\directml\ThirdPartyNotices.txt
```

Each ZIP gets a `<zip>.sha256` file with `<hash> *<file name>` and no trailing newline. Every package contains only
YOLOX-Tiny. `-IncludeNano` and `-IncludeSmall` remain available for intentional non-default ZIPs, but those outputs
are not valid installer input. Unexpected files, build artifacts such as `.pdb` or `.exe` files, blocked folders,
reparse points and a plugin DLL that contains a local folder path (a user profile path, the project folder or the
build folder) stop packaging, and a ZIP that fails its layout or pin checks is removed.

## Installers

After packaging both editions, run:

```powershell
pwsh -NoProfile -File .\scripts\test_installer_policy.ps1
pwsh -NoProfile -File .\scripts\build_installer.ps1
```

For each edition, the installer builder verifies the ZIP checksum, compares every staged file with the ZIP, applies
the edition's allowlist from `installer\payload-policy.json`, takes the v0.3.1 installed hashes from staging, and
generates an Inno include under `out\installer-build\<edition>` before invoking Inno Setup 6. The authoritative policy
holds only the hashes of earlier public releases, so documentation changes need no policy change, but the ZIPs and
installers must be rebuilt after any packaged file changes. It creates:

```text
out\release\obs-auto-framing-v0.3.1-windows-x64-installer.exe
out\release\obs-auto-framing-v0.3.1-windows-x64-directml-installer.exe
```

each with a `.sha256` file.

Both installers use the same AppId. Each compiles five known installation states: the v0.2.0 installer (11 files), and
the CPU (13 files) and DirectML (18 files) editions of v0.3.0 and v0.3.1. An installer accepts an existing installation
in any of those states. The uninstaller accepts only the two v0.3.1 states. A release that is missing from
`installer\payload-policy.json` cannot be upgraded, so add each published release there before the next one. The
ownership record is
`data\obs-plugins\obs-auto-framing\installer\install-manifest.ini` (schema 2, with an `Edition` key).

Runtime files go to their normal OBS locations. The installer puts the six documents under
`data\obs-plugins\obs-auto-framing\docs`, and Inno Setup keeps its uninstaller in
`data\obs-plugins\obs-auto-framing\installer`. Installing one edition over the other removes the other edition's
files only when setup created them and they are unchanged; otherwise it keeps them and logs why. The rules are in
[installation](install.md#switching-editions).

The build script requires Inno Setup 6.7.3 or newer and reads FileVersionInfo from the resolved `ISCC.exe`. If an
installed compiler reports the indeterminate value `0.0.0.0`, it reads the Inno package ProductVersion from the same
installation's generated uninstaller metadata. It prints the compiler path, detected version and minimum supported
version before compiling. The installers explicitly use `RedirectionGuard=yes`, `AllowUNCPath=no` and
`AllowNetworkDrive=no`; RedirectionGuard is defense-in-depth rather than a claim that every filesystem redirection
attack is impossible.

`scripts\test_installer_runtime.ps1` installs, upgrades, switches and uninstalls in disposable portable OBS folders
under `out\installer-runtime-tests`, with `/CURRENTUSER`. It needs `OBS-Studio-32.2.2-Windows-x64.zip` and the
published v0.1.1 ZIP, v0.2.0 ZIP and installer, and v0.3.0 ZIPs and installers of both editions in `out\tools`, and
checks each against its pinned SHA-256 before it creates or changes a test folder. It stops when `obs64.exe` is running
or when an uninstall entry for the AppId already exists. It never touches a real OBS installation.

## Release assets

The v0.3.1 Preview prerelease must contain exactly these eight assets, in this order:

```text
obs-auto-framing-v0.3.1-windows-x64-installer.exe
obs-auto-framing-v0.3.1-windows-x64-installer.exe.sha256
obs-auto-framing-v0.3.1-windows-x64.zip
obs-auto-framing-v0.3.1-windows-x64.zip.sha256
obs-auto-framing-v0.3.1-windows-x64-directml-installer.exe
obs-auto-framing-v0.3.1-windows-x64-directml-installer.exe.sha256
obs-auto-framing-v0.3.1-windows-x64-directml.zip
obs-auto-framing-v0.3.1-windows-x64-directml.zip.sha256
```

Generated staging, ZIP, checksum and installer files stay ignored by Git and must not be committed.

The publisher fetches `origin` immediately before a write, compares `HEAD`, local `main`, `origin/main` and a direct
`git ls-remote origin refs/heads/main` result, then passes the exact validated commit through `--target` together
with `--repo moorwp-jpg/Auto-Framing-For-OBS`. Final artifacts must be rebuilt and retested from merged `main`.
