# Auto Framing For OBS

[![CI](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/actions/workflows/ci.yml/badge.svg)](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/actions/workflows/ci.yml)     [![Downloads](https://img.shields.io/github/downloads/moorwp-jpg/Auto-Framing-For-OBS/total)](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/releases)     [![Release](https://img.shields.io/github/v/release/moorwp-jpg/Auto-Framing-For-OBS?include_prereleases)](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/releases)     [![Stars](https://img.shields.io/github/stars/moorwp-jpg/Auto-Framing-For-OBS)](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/stargazers)



Auto Framing For OBS is a native OBS Studio video filter for Windows that crops and pans a camera or video source to
keep a presenter or a group framed. It finds people with a YOLOX person detector running in ONNX Runtime, follows
them with a ByteTrack-style tracker and moves a virtual camera smoothly across the source. Detection runs on a worker
thread, never in the OBS render path.

## Status

Version 0.3.1 is a preview release for Windows x64. It is built against the OBS Studio 32.1.2 development files and
was tested with OBS Studio 32.2.2 on Windows 11. To report a bug, follow [SUPPORT.md](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/SUPPORT.md).

The filter offers:

- an **Auto Framing** on/off switch that passes the source through unchanged when off;
- user presets (Presenter Smooth by default), Presenter or Group tracking, framing presets, Tracking Speed, and a
  Minimum Zoom and Max Zoom range;
- a **Processing** choice: CPU, or GPU (experimental) in the DirectML package;
- YOLOX-Tiny as the bundled model, with optional YOLOX-Nano, YOLOX-S or a compatible custom YOLOX ONNX model;
- ByteTrack with low-confidence recovery and prediction between detector results, or the simpler IoU tracker;
- Subject Lock (Off, Lock Current Person or Manual);
- framing controls with buttons and hotkeys: pause and resume, wide shot and back to presenter;
- a **Framing** line and **Runtime Statistics** in the filter dialog, and a read-only
  [runtime status request](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/obs_websocket_api.md) for external tools over obs-websocket.

## Choose a package

Each release has two editions. Both contain the same filter and the YOLOX-Tiny model, and both start new filters on
CPU processing.

| Edition | Installer | Portable ZIP | Use it when |
| --- | --- | --- | --- |
| CPU (recommended) | `obs-auto-framing-v0.3.1-windows-x64-installer.exe` | `obs-auto-framing-v0.3.1-windows-x64.zip` | You want the standard package. |
| DirectML | `obs-auto-framing-v0.3.1-windows-x64-directml-installer.exe` | `obs-auto-framing-v0.3.1-windows-x64-directml.zip` | You want to try GPU processing on a DirectX 12 GPU. |

Install one edition per OBS folder. Running the other edition's installer replaces the installed edition. Every asset
has a `.sha256` file next to it.

## Quick install

1. Close OBS Studio.
2. Download the installer for your edition from the project's GitHub Releases page and check its SHA-256 checksum.
3. Run the installer and select the OBS folder that contains `bin\64bit\obs64.exe`. Administrator permission is
   needed when OBS is under Program Files.
4. Start OBS, select a video source, open **Filters**, and add the **Auto Framing** video filter.

The installers are not code-signed, so Windows SmartScreen may warn about them. Portable OBS folders, manual ZIP
installs, upgrades, edition switching and uninstalling are covered in [docs/install.md](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/install.md).

## First settings

New filters start with settings that suit most single-presenter scenes:

- Auto Framing: on
- Preset: `Presenter Smooth`
- Processing: `CPU`
- Detection Model: `Balanced - YOLOX-Tiny`
- Tracking Algorithm: `ByteTrack`
- Subject Lock Mode: `Lock Current Person`

`Presenter Smooth` uses the `Headroom` framing preset. Try `Presenter Fast` for a tighter shot that follows faster,
`Group` to keep several people in the shot, or `Low CPU` on a busy computer. Filters saved by earlier versions keep
their own settings. See [troubleshooting](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/troubleshooting.md) when the framing or the detection is not what you
expect.

## Framing controls

Use **Pause framing** to hold the current shot while detection and tracking continue. **Resume framing** glides from
the held crop to the presenter. **Return to wide shot** moves to the full frame at the filter's Tracking Speed.
**Back to presenter** glides from the current crop to the presenter.

The filter dialog shows the current mode on its **Framing** line. In OBS **Settings → Hotkeys**, each Auto Framing
filter has two pairs:

| Pair | First action | Second action |
| --- | --- | --- |
| Pause / Resume | Pause auto framing | Resume auto framing |
| Wide / Presenter | Return to wide shot | Back to presenter |

Bind the same key to both actions in a pair to make it a toggle. OBS saves the bindings with the scene collection.
Turning Auto Framing off clears the framing mode. Disabling the filter in OBS keeps the mode, and restarting OBS
starts the filter in presenter tracking.

If a scene collection has more than one Auto Framing filter, give each a distinct name, such as
"Auto Framing - Camera". OBS lists filter hotkeys under the filter's name, so filters with the same name show their
hotkeys under one heading.

Place Auto Framing above filters that crop or scale the source. If the captured frames and the filter output differ in
size for a second, presenter tracking moves to and holds the full frame. Video that OBS rotates, such as a Video
Capture Device with **Autorotation** turning the picture, is not supported; see
[Framing status](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/troubleshooting.md#framing-status).

## GPU processing (DirectML edition)

The DirectML edition adds **GPU (experimental)** to the Processing list. It needs a DirectX 12 GPU. In the CPU
edition the entry reads **GPU (not available in this package)** and cannot be selected.

- The filter picks the GPU that OBS renders on. When OBS renders on an integrated GPU and the system also has a
  discrete GPU, the filter uses the discrete GPU. The **Processing** line names the selected GPU.
- Status reads **Starting** while the GPU session is created. A first start on a GPU can take much longer than later
  starts, and closing OBS waits for a start that is still in progress.
- If the GPU cannot start, or keeps failing after one restart, the filter continues on the CPU and the Processing line
  gives the reason.
- GPU processing lowers CPU load. It does not change how the framing behaves.

## Runtime status for external tools

External tools can read one filter's state through obs-websocket with the vendor request `get_runtime_status`. The
request only reads state. See [docs/obs_websocket_api.md](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/obs_websocket_api.md).

## Build

Install Visual Studio 2026 or Build Tools for Visual Studio 2026 with the `Desktop development with C++` workload and
a Windows 10/11 SDK, CMake 3.28 or newer, and PowerShell 7 (`pwsh`). The `windows-x64` preset uses the
`Visual Studio 18 2026` generator.

The download, packaging, installer and release scripts require PowerShell 7. Run them with `pwsh -NoProfile -File`
as shown below; the project shell described next opens Windows PowerShell.

To open a project shell with CMake on `PATH`, run:

```powershell
.\scripts\project_shell.cmd
```

This opens a clean child PowerShell with one canonical `Path` variable. It avoids the duplicate `PATH`/`Path`
environment inherited by some terminal hosts, which otherwise makes MSBuild fail before compilation starts.
`activate_project_env.ps1` detects the same condition and opens this clean shell automatically. For a single command
without an interactive shell, use `start_clean_project_shell.ps1 -Command`, for example:

```powershell
.\scripts\start_clean_project_shell.ps1 -Command "cmake --preset windows-x64"
```

Build OBS Studio from source to get the `libobs` development files. Run these commands in the OBS source checkout,
not in this plugin directory:

```powershell
git clone --recursive --branch 32.1.2 https://github.com/obsproject/obs-studio.git C:\src\obs-studio
Set-Location C:\src\obs-studio
# Use these commands with the OBS 32.1.2 Visual Studio 2022 / Windows SDK 10.0.22621.0 toolchain:
cmake --preset windows-x64
cmake --build --preset windows-x64 --config RelWithDebInfo
```

With Visual Studio 2026 and a newer Windows SDK, configure `libobs` directly instead; the OBS 32.1.2 preset is pinned
to the older toolchain and SDK:

```powershell
Set-Location C:\src\obs-studio
cmake -S . -B build_x64 -G "Visual Studio 18 2026" -A x64 -DENABLE_BROWSER=OFF
cmake --build build_x64 --target libobs --config RelWithDebInfo
```

Return to this plugin directory, download the pinned ONNX Runtime and YOLOX-Tiny files, import the OBS development
files and build:

```powershell
pwsh -NoProfile -File .\scripts\download_onnxruntime.ps1
pwsh -NoProfile -File .\scripts\download_yolox_model.ps1
.\scripts\import_obs_dev_files.ps1 -ObsRoot C:\src\obs-studio -ObsBuildRoot C:\src\obs-studio\build_x64
.\scripts\build.ps1 -BuildConfig RelWithDebInfo
```

`scripts\build.ps1` runs CMake inside a clean child PowerShell with one canonical `Path` variable. To build, test
and create the CPU ZIP in one clean environment, run:

```powershell
.\scripts\build.ps1 -BuildConfig RelWithDebInfo -RunTests -Package
```

`download_yolox_model.ps1` defaults to YOLOX-Tiny. Use `-Model nano`, `-Model tiny`, `-Model s`, or `-Model all` to
add more models to `data\models`. The build fails early if ONNX Runtime, the YOLOX-Tiny model, or the OBS development
files are missing. CMake copies `onnxruntime.dll` beside the plugin binary.

The plugin loads models from its folder in the OBS data directory, where `install_to_obs.ps1` and the release
packages put them. For a development build that also loads models straight from `data\models`, configure with
`-DAUTO_FRAMING_DEVELOPMENT_MODEL_FALLBACK=ON`. Such a build stores that folder's path in the plugin, so release
packaging rejects it.

`import_obs_dev_files.ps1` needs both the OBS source tree and its Windows build directory. It copies the `libobs`
headers to `third_party/obs/include/libobs`, the configuration headers (`obs-config.h` and the generated
`obsconfig.h`), and `obs.lib` to `third_party/obs/lib/obs.lib`. A regular OBS Studio installation does not include
the import library.

### DirectML build

The DirectML edition is built in its own build directory against the ONNX Runtime DirectML package. Stage that runtime
outside `third_party/onnxruntime`, so the CPU runtime stays in place:

```powershell
pwsh -NoProfile -File .\scripts\download_onnxruntime_directml.ps1 -Destination out/ort-runtimes/1.24.4-dml
```

Then, in the project shell:

```powershell
cmake --preset windows-x64 -B build-dml -DONNXRUNTIME_ROOT=out/ort-runtimes/1.24.4-dml
cmake --build build-dml --config RelWithDebInfo
```

CMake copies `DirectML.dll` and `onnxruntime_providers_shared.dll` beside the plugin when the runtime folder has
them.

`buildspec.json` holds the plugin name and version. CMake uses it for `PROJECT_VERSION`, and packaging uses it for
release file names.

## Release packaging

Build the plugin, then create the CPU ZIP and, from the DirectML build, the DirectML ZIP:

```powershell
pwsh -NoProfile -File .\scripts\package_release.ps1
pwsh -NoProfile -File .\scripts\package_release.ps1 -BuildDir build-dml -IncludeDirectML
```

The script uses `RelWithDebInfo` when available and falls back to `Release` when no build configuration is given. It
checks the runtime files against their pins and against the build's ONNX Runtime folder, rejects unexpected files and
build artifacts such as `.pdb` or `.exe` files and a plugin DLL that contains a local folder path, verifies the ZIP
layout and writes a SHA-256 checksum next to the ZIP.
YOLOX-Tiny is always included. `-IncludeNano` and `-IncludeSmall` add YOLOX-Nano or YOLOX-S for intentional
non-default ZIPs, which the installers do not accept.

With both ZIPs in `out\release`, build both installers with Inno Setup 6.7.3 or newer:

```powershell
pwsh -NoProfile -File .\scripts\build_installer.ps1
```

Release outputs:

```text
out\release\obs-auto-framing-v0.3.1-windows-x64-installer.exe
out\release\obs-auto-framing-v0.3.1-windows-x64.zip
out\release\obs-auto-framing-v0.3.1-windows-x64-directml-installer.exe
out\release\obs-auto-framing-v0.3.1-windows-x64-directml.zip
```

Each has a `.sha256` file. Layouts and installer rules are in [docs/release_layout.md](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/release_layout.md), and
the release steps are in [docs/release_checklist.md](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/release_checklist.md).

## GitHub release

Release files are generated artifacts. They stay out of Git and are attached to GitHub Releases by
`scripts\publish_release.ps1`:

```powershell
pwsh -NoProfile -File .\scripts\publish_release.ps1
```

The default dry run checks the eight release assets, the release notes and GitHub CLI authentication, then prints the
`gh release create` command with the exact `main` commit in `--target` and the public repository in `--repo`. Use
`-NoAuthCheck` only for a dry run. A publishing run fetches `origin main --tags` and checks the remote `main` commit.
After the release changes are merged, rebuild and test the exact artifacts from `main`, then create a draft
prerelease for inspection:

```powershell
pwsh -NoProfile -File .\scripts\publish_release.ps1 -Publish -Draft
```

Do not publish or tag from a feature branch. Publish the inspected draft only after final maintainer review.

## Development checks

The canonical contributor check configures and builds the portable core code, runs CTest, checks formatting, parses
the PowerShell scripts and runs the release policy tests. It does not need OBS, ONNX Runtime or model files:

```powershell
pwsh -NoProfile -File scripts/verify_repo.ps1 -Clean
```

To build only the core tracker and crop-controller tests:

```powershell
cmake --preset windows-core-tests
cmake --build --preset windows-core-tests
ctest --test-dir build_tests -C RelWithDebInfo
```

See [CONTRIBUTING.md](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/CONTRIBUTING.md), [architecture](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/architecture.md),
[dependencies](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/dependencies.md) and [CI](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/ci.md).

## License

This project is licensed under the GNU General Public License version 2 or (at your option) any later version
(`GPL-2.0-or-later`), with an additional permission for combining it with ONNX Runtime and DirectML. See
[LICENSE](LICENSE). Bundled third-party files are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Notes

- The ONNX backend expects YOLOX-style output with COCO class `0` as person. It checks every class score and accepts
  a detection only when the person score is strong enough and is the best or near-best class.
- Detection Model choices are Fast - YOLOX-Nano, Balanced - YOLOX-Tiny, Accurate / Slower - YOLOX-S and Custom ONNX.
  YOLOX-S can be more accurate but is slower on CPU; raise Detection Interval to around `300` ms or return to Tiny if
  OBS feels CPU-bound.
- Presets set the model, tracker, tracking mode, Tracking Speed, Detection Interval, Max Zoom, framing preset and
  Tracking Sensitivity. Presets keep the Processing choice. Low CPU keeps YOLOX-Tiny and raises Detection Interval.
- Minimum Zoom limits how wide the crop can go while a subject is tracked, and Max Zoom limits how tight it can go.
  Minimum Zoom defaults to `1.0` and does not stop the return to the full frame when nobody is tracked.
- New filters start with Subject Lock set to `Lock Current Person`, which locks the framed person once they move.
  Existing filters keep their mode. Clicking **Lock Current Subject** while the mode is Off switches to Manual and locks
  the current subject.
- Between detector results, ByteTrack predicts track motion so the crop stays responsive when inference is slower
  than the OBS frame rate. If detections go stale, prediction slows and then holds the last box instead of drifting.
- Supported capture formats include RGBA, BGRA/BGRX, BGR3, Y800, NV12, I420, I422, I444, AYUV, I010, P010, YUY2, UYVY
  and YVYU.
- If ONNX Runtime cannot start or inference fails, detections stop and the crop eases back to the full frame.
