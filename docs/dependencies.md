# Dependencies and licences

This page lists what the plugin depends on, where each part comes from, its licence and where it ships. The pinned
hashes and sizes live in `scripts/artifact_manifest.json`; this page does not repeat them.

## Shipped in packages

| Component | Version | Source | Licence | Ships in |
| --- | --- | --- | --- | --- |
| ONNX Runtime (CPU) | 1.24.4 | NuGet `Microsoft.ML.OnnxRuntime` 1.24.4 | MIT | `onnxruntime.dll` in the CPU package; `onnxruntime_providers_shared.dll` in the DirectML package |
| ONNX Runtime with DirectML | 1.24.4 | NuGet `Microsoft.ML.OnnxRuntime.DirectML` 1.24.4 | MIT | `onnxruntime.dll` in the DirectML package |
| DirectML | 1.15.4 | NuGet `Microsoft.AI.DirectML` 1.15.4 | Microsoft Software License Terms for DirectML, which allow distribution in applications that use machine-learning frameworks on Windows | `DirectML.dll` in the DirectML package |
| YOLOX-Tiny | 0.1.1rc0 | YOLOX GitHub release | Apache-2.0 | every package (default model) |
| YOLOX-Nano, YOLOX-S | 0.1.1rc0 | YOLOX GitHub release | Apache-2.0 | only with optional package flags |

The plugin itself is licensed under GPL-2.0-or-later, with an additional permission for combining it with ONNX Runtime
and DirectML (see [LICENSE](../LICENSE)). [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md) ships in every package,
and the ONNX Runtime and DirectML licence files ship under `data/obs-plugins/obs-auto-framing/licenses/`. The notices
file includes the Apache-2.0 licence text for the YOLOX models.

## Build and runtime dependencies (not shipped)

| Component | Version | Source | Licence | Notes |
| --- | --- | --- | --- | --- |
| OBS Studio SDK (libobs headers and import library) | 32.1.2 | imported from an OBS Studio source checkout and build by `scripts/import_obs_dev_files.ps1` | GPL-2.0-or-later | Build input only and not hash-pinned. |
| OBS Studio | tested on 32.2.2 | the user's installation | GPL-2.0-or-later | Built against libobs 32.1.2. |
| obs-websocket | 5.7.4 in OBS 32.2.2, vendor API version 3 | part of OBS Studio | GPL-2.0-or-later | Optional. The plugin calls it through OBS proc handlers and bundles none of its code. |
| Inno Setup | 6.7.3 or newer | the compiler found by `scripts/build_installer.ps1` | Inno Setup licence | Builds the installers. The installers are not code-signed. |
| PowerShell | 7 or newer | Microsoft | MIT | The release, packaging and runtime-download scripts require PowerShell 7 (`pwsh`). |
| GitHub Actions | `actions/checkout` and `actions/upload-artifact` pinned by commit | GitHub | MIT | The CI workflow has read-only contents permission. |

## ONNX Runtime version

Both packages use ONNX Runtime 1.24.4:

- `Microsoft.ML.OnnxRuntime.DirectML` ends at 1.24.4, while the CPU-only package continues past it. Moving only the
  CPU package would ship two ONNX Runtime versions.
- DirectML GPU selection relies on the device metadata that 1.24.4 reports (see
  [architecture](architecture.md#directml-gpu-selection)).
- 1.24.4 includes the 1.24.1 fix for external-data path traversal and the 1.24.2 fix for an out-of-bounds read in
  ArrayFeatureExtractor.
- Later releases list fixes that 1.24.4 lacks: ONNX Runtime 1.25.0 fixed the Pad (reflect mode), cross-entropy,
  MaxUnpool and RoiAlign operators. The bundled ONNX shape-inference code may also carry CVE-2026-14647 (an
  out-of-bounds read in ONNX up to 1.21.x).
- Only a crafted model file can trigger these flaws. The bundled models use none of those operators. A custom model
  file must therefore be trusted; see [SECURITY.md](../SECURITY.md).

## Acquisition

`scripts/download_onnxruntime.ps1` and `scripts/download_onnxruntime_directml.ps1` download the NuGet packages above,
check them against their pins and stage the runtime under `third_party/onnxruntime` unless `-Destination` names
another folder.
`scripts/download_yolox_model.ps1` downloads the YOLOX models. A file already on disk is reused only when its hash and
size match the pin.

## Integrity

- Every artifact in `scripts/artifact_manifest.json` (the ONNX Runtime and DirectML packages and the YOLOX models) is
  pinned by SHA-256 and size, and the package members used are pinned by hash. `scripts/verify_repo.ps1` runs the
  integrity checks.
- Release packaging checks the packaged runtime DLLs and YOLOX models against their pins.
- Model files are not hash-checked when the plugin loads them.
- The OBS SDK import is a build input and is not hash-pinned.
