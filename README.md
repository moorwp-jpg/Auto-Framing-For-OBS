# Auto Framing For OBS

[![GitHub Actions CI status](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/actions/workflows/ci.yml/badge.svg)](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/actions/workflows/ci.yml)
[![Package downloads](https://raw.githubusercontent.com/moorwp-jpg/Auto-Framing-For-OBS/project-stats/downloads.svg)](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/releases)
[![Current preview](https://raw.githubusercontent.com/moorwp-jpg/Auto-Framing-For-OBS/project-stats/preview.svg)](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/releases)
[![GitHub stars](https://raw.githubusercontent.com/moorwp-jpg/Auto-Framing-For-OBS/project-stats/stars.svg)](https://github.com/moorwp-jpg/Auto-Framing-For-OBS)
[![Windows x64](https://raw.githubusercontent.com/moorwp-jpg/Auto-Framing-For-OBS/project-stats/platform.svg)](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/install.md)
[![GPL v2 or later](https://raw.githubusercontent.com/moorwp-jpg/Auto-Framing-For-OBS/project-stats/license.svg)](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/LICENSE)


**Free and open source automatic framing for OBS Studio on Windows.**

**Auto Framing For OBS** keeps you in the shot as you move. This video filter automatically
tracks people in your camera feed and smoothly pans and zooms a virtual camera within the video. You can walk to
a whiteboard while the shot follows you, switch to group framing for a guest or hold a wide shot with a hotkey.

Person detection and tracking run locally on your computer. They require no account or cloud inference.

**[Download v0.3.1 Preview](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/releases/tag/v0.3.1)** · [Project website](https://moorwp-jpg.github.io/Auto-Framing-For-OBS/) · [Installation guide](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/install.md) · [Documentation](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/tree/main/docs)

[Troubleshooting](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/troubleshooting.md) · [How to report a bug](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/SUPPORT.md) · [Report an issue](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/issues/new/choose)

**Windows x64 only.** This preview was tested with **OBS Studio 32.2.2 on Windows 11** and built against the
OBS Studio 32.1.2 development files.

## Choose an edition

Start with **CPU**. Both editions include the same filter and YOLOX-Tiny person detector. New filters use CPU
processing in both. Choose an installer for guided setup or a ZIP for a [manual or portable installation](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/install.md#portable-or-manual-zip).

- **CPU (recommended)** uses the processor for person detection.
- **DirectML** adds optional GPU acceleration for person detection. Select **GPU (experimental)** under
  **Processing** in the filter. It requires
  a DirectX 12 GPU. The first start can take longer. If GPU processing fails to start or keeps failing after
  one restart, the filter falls back to CPU. Switch back to CPU if OBS stutters.

Install one edition per OBS folder. See [switching editions](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/install.md#switching-editions) for upgrade and ZIP instructions.

## Install and verify

**The installers are unsigned.** Windows SmartScreen may warn you. Download only from the project's
[GitHub releases](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/releases) and verify the SHA-256 checksum before running an installer or extracting a ZIP.

### v0.3.1 Preview downloads

| Edition | Windows installer | Portable ZIP |
| --- | --- | --- |
| CPU (recommended) | [CPU installer](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/releases/download/v0.3.1/obs-auto-framing-v0.3.1-windows-x64-installer.exe) · [CPU installer SHA-256](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/releases/download/v0.3.1/obs-auto-framing-v0.3.1-windows-x64-installer.exe.sha256) | [CPU ZIP](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/releases/download/v0.3.1/obs-auto-framing-v0.3.1-windows-x64.zip) · [CPU ZIP SHA-256](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/releases/download/v0.3.1/obs-auto-framing-v0.3.1-windows-x64.zip.sha256) |
| DirectML | [DirectML installer](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/releases/download/v0.3.1/obs-auto-framing-v0.3.1-windows-x64-directml-installer.exe) · [DirectML installer SHA-256](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/releases/download/v0.3.1/obs-auto-framing-v0.3.1-windows-x64-directml-installer.exe.sha256) | [DirectML ZIP](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/releases/download/v0.3.1/obs-auto-framing-v0.3.1-windows-x64-directml.zip) · [DirectML ZIP SHA-256](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/releases/download/v0.3.1/obs-auto-framing-v0.3.1-windows-x64-directml.zip.sha256) |

1. Close OBS Studio. Download your installer and its matching `.sha256` file from the table or under **Assets**
   on the [preview release page](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/releases/tag/v0.3.1).
2. Open PowerShell in your download folder. For the recommended CPU installer, run the command below.
   Substitute the filename for a different download.

   ```powershell
   Get-FileHash -Algorithm SHA256 -LiteralPath .\obs-auto-framing-v0.3.1-windows-x64-installer.exe
   ```

3. Open the matching `.sha256` file in a text editor. Compare the entire hash with the `Hash` value in PowerShell.
   If they differ, discard the download.
4. Run the verified installer. Select the OBS folder containing `bin\64bit\obs64.exe`. Installation under
   Program Files requires administrator permission.
5. Start OBS. Right-click your camera or video source, open **Filters** and add **Auto Framing** under
   **Effect Filters**. Place it above filters that crop or scale the source.

## Frame your shot

- **Follow one person.** Start with **Presenter Smooth**, the default preset. It uses **Headroom** framing.
  Try **Presenter Fast** for a tighter shot that follows you more quickly.
- **Include a group.** Choose **Group** to keep several people in view. Try **Low CPU** if your computer is busy.
- **Adjust the crop.** Choose a **Framing Preset** such as **Balanced**, **Tight** or **Full Body**. Use
  **Tracking Speed** to adjust camera movement and **Minimum Zoom** and **Max Zoom** to limit the crop.
- **Lock onto the presenter.** In Presenter mode, **Lock Current Person** locks onto the person already
  framed once they move. For manual control, choose **Manual** and click **Lock Current Subject**.
  Use **Unlock Subject** to release the lock. Set **Subject Lock Mode** to **Off** to track without a lock.

### Manual framing and hotkeys

Detection and tracking continue while you hold a shot or show the full frame. Use the filter buttons or
assign the corresponding hotkeys in **Settings → Hotkeys**.

- **Pause framing** holds the current crop. **Resume framing** glides back to the presenter. In Hotkeys,
  these actions are **Pause auto framing** and **Resume auto framing**.
- **Return to wide shot** moves to the full frame. **Back to presenter** resumes following from that shot.

Bind the same key to both actions in a pair to toggle between them. Give each filter a distinct name so you
can find its hotkeys. Turn **Auto Framing** off to pass the source through unchanged.

## Known limitations

- The filter does not support video rotated by OBS, including camera **Autorotation**. A 180° turn can
  cause incorrect framing because the frame dimensions stay the same.
- In **Lock Current Person**, someone standing still nearby for three seconds can take over the shot if
  they appear at least 1.5 times as large as the presenter.
- A person on a screen can hold the lock if they appear larger than about two thirds of the presenter's size.
  Try **Manual** when someone stands close to the camera or a screen is in view.
- After **Unlock Subject**, automatic locking waits until nobody is in view before it can lock again.

Check the **Framing** line and **Runtime Statistics** in the filter dialog. See the
[preview release notes](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/release_notes/v0.3.1.md#known-limitations) and [troubleshooting guide](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/troubleshooting.md) for details.

## Help and feedback

If the filter helps you, **star this repository** and [share feedback or request a feature](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/issues).
For a bug, include your OBS and Windows versions, edition, processing choice and sanitized runtime details.
Follow the [support guide](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/SUPPORT.md) before sharing logs. Report security concerns privately using the
[security policy](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/SECURITY.md).

Load only trusted [optional models](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/install.md#default-model-policy). External tools can read filter status through the
[obs-websocket API](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/obs_websocket_api.md). Keep obs-websocket authentication enabled.

## Development

[Build, test and release guide](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/development.md) · [Contributing](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/CONTRIBUTING.md) · [Architecture](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/architecture.md) · [Dependencies](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/dependencies.md) · [CI checks](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/ci.md)

See the [website maintenance guide](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/website.md) and
[statistics and badges](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/project-stats.md) for release updates.

## License

This project is licensed under the GNU General Public License version 2 or (at your option) any later version
(`GPL-2.0-or-later`), with an additional permission for combining it with ONNX Runtime and DirectML. See
[LICENSE](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/LICENSE). Bundled third-party files are listed in [THIRD_PARTY_NOTICES.md](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/THIRD_PARTY_NOTICES.md).
