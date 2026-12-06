# Third-Party Notices

Auto Framing For OBS release packages bundle third-party runtime and model files. Keep this notice, and the licence
files listed below, with redistributed copies.

Auto Framing For OBS itself is licensed under the GNU General Public License version 2 or (at your option) any later
version, with an additional permission for combining it with ONNX Runtime and DirectML. See [LICENSE](LICENSE).

Release packages place the third-party licence files under:

```text
data/obs-plugins/obs-auto-framing/licenses/
```

## ONNX Runtime (both packages)

- CPU package: `obs-plugins/64bit/onnxruntime.dll` from the NuGet package `Microsoft.ML.OnnxRuntime` 1.24.4
- DirectML package: `obs-plugins/64bit/onnxruntime.dll` from the NuGet package `Microsoft.ML.OnnxRuntime.DirectML`
  1.24.4, and `obs-plugins/64bit/onnxruntime_providers_shared.dll` from `Microsoft.ML.OnnxRuntime` 1.24.4
- Upstream project: https://github.com/microsoft/onnxruntime
- License: MIT
- Copyright: Microsoft Corporation
- Licence files: `licenses/onnxruntime/LICENSE` and `licenses/onnxruntime/ThirdPartyNotices.txt`

## DirectML (DirectML package only)

- Bundled file: `obs-plugins/64bit/DirectML.dll` from the NuGet package `Microsoft.AI.DirectML` 1.15.4
- Upstream information: https://aka.ms/DirectML
- License: Microsoft Software License Terms for Microsoft DirectX Machine Learning (DirectML)
- Copyright: Microsoft Corporation
- Licence files: `licenses/directml/LICENSE.txt` (the DirectML licence terms), `licenses/directml/LICENSE-CODE.txt`
  (MIT, for code in that NuGet package) and `licenses/directml/ThirdPartyNotices.txt`

## YOLOX ONNX Models

- Bundled by default: `data/obs-plugins/obs-auto-framing/models/yolox_tiny.onnx`
- Optional package flags may include: `yolox_nano.onnx`, `yolox_s.onnx`
- Upstream project: https://github.com/Megvii-BaseDetection/YOLOX
- Model download source: https://github.com/Megvii-BaseDetection/YOLOX/releases/tag/0.1.1rc0
- License: Apache-2.0
- Copyright: Megvii Inc.

YOLOX-Tiny is the recommended default model for this preview release. YOLOX-Nano and YOLOX-S are optional
release-package additions.

## Build-time dependencies

Building the plugin uses the OBS Studio development files (`libobs`, GPL-2.0-or-later). They are not bundled in
release packages. The optional runtime status request talks to obs-websocket through OBS's own interfaces; no
obs-websocket code is bundled.
