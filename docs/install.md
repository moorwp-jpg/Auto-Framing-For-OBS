# Install Auto Framing For OBS

Auto Framing For OBS v0.3.1 Preview comes in two editions, each as a Windows installer and as a portable ZIP:

| Edition | Installer | ZIP |
| --- | --- | --- |
| CPU (recommended) | `obs-auto-framing-v0.3.1-windows-x64-installer.exe` | `obs-auto-framing-v0.3.1-windows-x64.zip` |
| DirectML | `obs-auto-framing-v0.3.1-windows-x64-directml-installer.exe` | `obs-auto-framing-v0.3.1-windows-x64-directml.zip` |

Both editions contain the same filter and the YOLOX-Tiny model and start new filters on CPU processing. The DirectML
edition adds the ONNX Runtime DirectML runtime, which makes **GPU (experimental)** available under **Processing**. It
needs a DirectX 12 GPU. Install one edition per OBS folder.

## Windows installer (recommended)

1. Close OBS Studio.
2. Download the installer for your edition and its `.sha256` file from the [v0.3.1 Preview release](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/releases/tag/v0.3.1).
3. In PowerShell, run `Get-FileHash -Algorithm SHA256 -LiteralPath .\obs-auto-framing-v0.3.1-windows-x64-installer.exe`
   from the download folder. Use the matching filename for DirectML. Compare the full hash with the one in the
   corresponding `.sha256` file. Run the installer only if they match.
4. Run the installer. Administrator permission is required when OBS is under Program Files.
5. Select the OBS folder that contains `bin\64bit\obs64.exe`.
6. Start OBS, select a video source, open **Filters**, and add the **Auto Framing** video filter.

Windows lists the installation as `Auto Framing For OBS`, or `Auto Framing For OBS (DirectML)` for the DirectML
edition.

The installer supports the standard Program Files installation, local custom installation folders, local portable OBS
folders and prepared local development or runtime folders. UNC paths and mapped network drives are not supported. It
refuses a folder without `bin\64bit\obs64.exe` and never creates a fake OBS installation. It also refuses to install,
upgrade, repair or uninstall while `obs64.exe` is running.

`RedirectionGuard=yes` is enabled as defense-in-depth against unprivileged NTFS junction and symbolic-link
redirection. This mitigation does not make every filesystem or junction attack impossible.

For an unattended installation into a user-writable portable or test folder, pass `/CURRENTUSER` together with Inno
Setup's silent options and `/DIR=<OBS root>`. Program Files installations keep the administrator requirement. Silent
validation failures return a nonzero exit code.

The installers are not code-signed. Windows SmartScreen may warn about an unrecognized application; check the SHA-256
checksum and that the file came from the project's GitHub Release before you continue.

## Portable or manual ZIP

1. Close OBS Studio.
2. Download the ZIP and its matching `.sha256` file from the [v0.3.1 Preview release](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/releases/tag/v0.3.1).
3. Check the ZIP with `Get-FileHash -Algorithm SHA256` as above and compare the full hash with the checksum file.
4. Find the OBS folder that contains `bin\64bit\obs64.exe`.
5. Extract the verified ZIP for your edition into that folder.
6. Start OBS and add the **Auto Framing** video filter.

Both ZIPs install these files:

```text
obs-plugins\64bit\obs-auto-framing.dll
obs-plugins\64bit\onnxruntime.dll
data\obs-plugins\obs-auto-framing\effects\crop.effect
data\obs-plugins\obs-auto-framing\locale\en-US.ini
data\obs-plugins\obs-auto-framing\models\yolox_tiny.onnx
data\obs-plugins\obs-auto-framing\licenses\onnxruntime\LICENSE
data\obs-plugins\obs-auto-framing\licenses\onnxruntime\ThirdPartyNotices.txt
```

The DirectML ZIP carries the DirectML build of `onnxruntime.dll` and adds:

```text
obs-plugins\64bit\DirectML.dll
obs-plugins\64bit\onnxruntime_providers_shared.dll
data\obs-plugins\obs-auto-framing\licenses\directml\LICENSE.txt
data\obs-plugins\obs-auto-framing\licenses\directml\LICENSE-CODE.txt
data\obs-plugins\obs-auto-framing\licenses\directml\ThirdPartyNotices.txt
```

Each ZIP also has `README.md`, `LICENSE`, `SECURITY.md`, `THIRD_PARTY_NOTICES.md`, `docs\install.md` and
`docs\troubleshooting.md` at its top level, so extracting into the OBS folder places them there. OBS does not use
them. The installers put the same documents under `data\obs-plugins\obs-auto-framing\docs`.

## Upgrades

The installers use one stable AppId across public versions and remember the selected OBS folder. Repair and upgrade
default to that folder and check it again before writing. A silent repair fails when the remembered folder is no
longer valid, unless `/DIR=<valid OBS root>` is supplied.

The v0.3.1 installers upgrade:

- an installation made by the v0.2.0 installer or by either v0.3.0 installer;
- the exact files of the published v0.1.1 and v0.2.0 ZIPs, which setup recognizes by their SHA-256 hashes;
- an installation of either v0.3.1 edition;
- the files of the same edition's v0.3.0 or v0.3.1 ZIP. The two editions' plugin and runtime files differ, so to move a
  manual ZIP install to the other edition, first run the installer of the edition you extracted, then the other
  edition's installer.

An installer stops at an installation made by a newer version. To go back to v0.3.0, uninstall v0.3.1, then run the
v0.3.0 installer.

After an upgrade from a manual ZIP install, setup owns the plugin's own files and can remove them on uninstall. The
shared runtime files described below count as pre-existing and stay on uninstall. OBS scenes, profiles, source
settings and plugin configuration are never removed.

Every destination file is checked before anything is written. A file that is neither recorded by a valid installation
record nor an exact file of a recognized public package stops setup as unknown or locally modified. Setup does not
overwrite or back up that file and leaves every payload file unchanged. Move such files out of the OBS folder, then
run setup again.

`onnxruntime.dll`, and in the DirectML edition `DirectML.dll` and `onnxruntime_providers_shared.dll`, live in OBS's
shared `obs-plugins\64bit` folder and are treated as shared. An identical existing file is reused. A recognized file
from an earlier public release is replaced. Any other version stops setup instead of being silently replaced, because
another plugin may depend on it. A shared file that existed before Auto Framing For OBS installed it is kept on
uninstall.

## Switching editions

Run the other edition's installer on the same OBS folder. It replaces the installed edition:

- From CPU to DirectML, setup replaces `onnxruntime.dll` with the DirectML build and adds the DirectML files.
- From DirectML to CPU, setup installs the CPU runtime and removes `DirectML.dll`,
  `onnxruntime_providers_shared.dll` and the DirectML licence files, but only files that setup created and that are
  unchanged. It keeps any of them that existed before or were changed since, and records each decision in the setup
  log. Switching never stops because of these files.

Filters keep their saved settings. A filter set to GPU processing runs on the CPU in the CPU edition, and its
Processing line says that GPU processing is not available in this package.

For manual ZIP installs, extract the other edition's ZIP over the existing files. When going from DirectML to CPU,
`DirectML.dll`, `onnxruntime_providers_shared.dll` and the `licenses\directml` folder stay behind; remove them if no
other OBS plugin uses them.

## Default model policy

Every package contains only `yolox_tiny.onnx`. YOLOX-Nano, YOLOX-S and compatible custom YOLOX models remain
optional; see [model download options](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/development.md#build).

To use YOLOX-Nano or YOLOX-S with an installed or extracted copy, run
`pwsh -NoProfile -File .\scripts\download_yolox_model.ps1 -Model nano` (or `-Model s`) in a checkout of this
repository. The script checks the file against its pinned hash and saves it in `data\models`. Copy
`yolox_nano.onnx` or `yolox_s.onnx` from there to `<ObsRoot>\data\obs-plugins\obs-auto-framing\models`. Without
the file, the filter status shows `Model missing` and the OBS log names the file.

Recommended first settings, which new filters already use:

- Auto Framing: on
- Preset: `Presenter Smooth` (Headroom framing)
- Processing: `CPU`
- Detection Model: `Balanced - YOLOX-Tiny`
- Tracking Algorithm: `ByteTrack`
- Subject Lock Mode: `Lock Current Person`

## Uninstall

Close OBS first. Remove Auto Framing For OBS through Windows **Installed apps**, or run the uninstaller under:

```text
<ObsRoot>\data\obs-plugins\obs-auto-framing\installer
```

The uninstaller works only from the payload list compiled into it; the installation record cannot add deletion
targets. A file is removed only when the record is complete and valid, the file's path and hash match what setup
installed, and setup created it. The uninstaller keeps:

- every payload file when the record is missing, incomplete or changed, and logs the reason;
- files changed since installation;
- files that existed before installation, including a shared runtime that was already there.

After cleanup it removes the record and the empty Auto Framing For OBS folders. It never deletes generic OBS folders.

For a ZIP install, close OBS and remove `obs-plugins\64bit\obs-auto-framing.dll` and
`data\obs-plugins\obs-auto-framing`. Remove `obs-plugins\64bit\onnxruntime.dll`, and for the DirectML edition
`DirectML.dll` and `onnxruntime_providers_shared.dll`, only when no other OBS plugin depends on them.

## Development and runtime installation

For local testing against an OBS build or runtime folder:

```powershell
.\scripts\install_to_obs.ps1 `
    -PluginBuildDir .\build_x64\bin\RelWithDebInfo `
    -ObsRuntimeRoot <ObsRuntimeRoot>
```

`install_to_obs.ps1` is for local testing only. `scripts\package_release.ps1` and `scripts\build_installer.ps1` create
the release files; see the [release layout](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/release_layout.md).
