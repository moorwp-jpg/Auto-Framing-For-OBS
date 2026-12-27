# Troubleshooting

## Framing status

The filter dialog shows the current framing mode on its **Framing** line:

- **Framing: Following the presenter** uses the current presenter crop.
- **Framing: Paused - holding the shot** holds the displayed crop while detection and tracking continue. Use
  **Resume framing** to follow again.
- **Framing: Wide shot** moves toward or holds the full frame. Use **Back to presenter** to follow again.
- **Framing: Off - Auto Framing is turned off** means the Auto Framing checkbox is off. The source shows the full
  frame, and the pause and wide buttons and hotkeys have no effect until you turn it back on.
- **Framing: Full frame - move Auto Framing above filters that crop or scale this source** means the captured frames
  have differed in size from the filter output for at least one second. Move Auto Framing above filters such as
  Crop/Pad or Scaling/Aspect Ratio to restore presenter framing.
- **Framing: Full frame - this source's video is rotated, which Auto Framing does not support** means the filter
  output has had the captured frames' width and height swapped for at least one second. OBS does this when a Video
  Capture Device's **Autorotation** setting turns the picture of a camera that reports a 90° or 270° orientation.
  Auto Framing finds people in the frames before they are turned, so it holds the full frame rather than framing the
  wrong area. Use the camera in its normal landscape orientation, or turn off **Autorotation** in the camera's
  properties, which shows the picture as the camera sends it. A camera that reports a 180° turn keeps its size, so
  Auto Framing cannot detect it and frames the wrong area. A filter above Auto Framing whose output swaps the width and
  height shows the same message.

Turning Auto Framing off resets the mode to **Framing: Following the presenter** when you turn it back on.

If **Settings → Hotkeys** shows the Auto Framing hotkeys more than once, more than one Auto Framing filter has the
same name. OBS lists filter hotkeys under the filter's name only, so a set may control a filter on another source.
Rename the filters, for example "Auto Framing - Camera" and "Auto Framing - Media". Their bindings stay with them.

## Auto Framing Does Not Appear In OBS

Confirm the plugin DLL was installed to:

```text
<ObsRuntimeRoot>\obs-plugins\64bit\obs-auto-framing.dll
```

Confirm you launched OBS from the same folder you installed into. If you use an OBS source build, start the OBS
executable under the matching `rundir\<Config>` folder.

Open the OBS log and search for `obs-auto-framing`. You should see the load message, for example
`[obs-auto-framing] loaded (version 0.3.1 Preview; public build, commit <commit>)`, and the filter registration.

## Missing onnxruntime.dll

OBS must find `onnxruntime.dll` beside the plugin DLL:

```text
<ObsRuntimeRoot>\obs-plugins\64bit\onnxruntime.dll
```

For an installer release, close OBS and run the installer again to repair. For a manual release, extract the v0.3.1
ZIP for your edition into the OBS folder again. Both include `onnxruntime.dll`. The installer reuses an identical
existing runtime and refuses to silently replace a different shared runtime.

For a local development install, run:

```powershell
.\scripts\install_to_obs.ps1 -PluginBuildDir .\build_x64\bin\RelWithDebInfo -ObsRuntimeRoot <ObsRuntimeRoot>
```

If OBS still reports a missing DLL, make sure you installed into the same OBS folder you are launching.

## Missing Model File

For bundled model qualities, the plugin loads the selected model from its data folder:

```text
<ObsRuntimeRoot>\data\obs-plugins\obs-auto-framing\models\<model file>
```

A development build configured with `-DAUTO_FRAMING_DEVELOPMENT_MODEL_FALLBACK=ON` also looks in `data\models` of the
build project. Release packages are built without that option.

The bundled model filenames are:

- Fast - YOLOX-Nano: `yolox_nano.onnx`
- Balanced - YOLOX-Tiny: `yolox_tiny.onnx`
- Accurate / Slower - YOLOX-S: `yolox_s.onnx`

Custom ONNX uses only the Custom Model Path selected in the filter settings.

If no model exists, OBS should not crash. The filter status shows `Model missing`, and the crop eases back to the full
frame. Every v0.3.1 Preview installer and ZIP includes `yolox_tiny.onnx`.

The OBS log names the missing file once for each detector change, for example:

```text
[obs-auto-framing] detector model missing for generation=2 model_family=YOLOX model_variant=Accurate / Slower - YOLOX-S model_file=yolox_s.onnx; person detection is off until this file is in the plugin's models folder or another model is chosen
```

## crop.effect Not Loading

Confirm the effect file exists at:

```text
<ObsRuntimeRoot>\data\obs-plugins\obs-auto-framing\effects\crop.effect
```

If the file is missing, repair the installation or extract the ZIP again. For a development install, rerun
`scripts\install_to_obs.ps1`. If the file exists but fails to compile, the OBS log shows `crop effect messages` or
`failed to load crop effect`.

## No Detections

Check these items:

- Auto Framing is on at the top of the filter settings.
- Processing is set to `CPU` or `GPU (experimental)`.
- Debug Overlay is enabled.
- The status field says `Running`.
- The log shows that ONNX Runtime started and the resolved `yolox_tiny.onnx` path.
- Detection Model points to an installed model. `Balanced - YOLOX-Tiny` is the default and recommended model.
- In Simple IoU mode, the Simple IoU Detection Confidence threshold is not too high. Try `0.25` to `0.35`.
- In ByteTrack mode, Detector Candidate Floor (YOLOX / Advanced ByteTrack) controls how low the detector output can go
  before the tracker sees it. Try `0.05` to `0.10` if weak boxes are missing.
- The source contains a visible full or upper-body person.
- OBS is sending a frame format the capture path supports. Unsupported formats are logged once.

## Auto Framing Is Off

The top-level Auto Framing checkbox is a quick bypass. When it is off, OBS shows the original source without crop or
pan, no frames are captured or sent for detection, and the runtime status says `Auto framing disabled.`

Turn Auto Framing back on to resume detection and tracking with the same saved settings. The filter clears stale
detections, tracks and crop state during the transition so the crop can restart cleanly.

## Minimum Zoom And Max Zoom Feel Wrong

Minimum Zoom and Max Zoom form the allowed zoom range while a subject or group is tracked:

- Minimum Zoom stops the crop from zooming out wider than the configured value.
- Max Zoom stops the crop from zooming in tighter than the configured value.
- Minimum Zoom is clamped so it cannot exceed Max Zoom.
- If no subject is tracked, Minimum Zoom does not hold the crop in; the crop can still ease back to the full frame.

Keep Minimum Zoom at `1.0` for the widest framing. Raise it when you want a tracked presenter or group to stay more
tightly framed.

## Unsupported Source Frame Format

If the status says `Unsupported source frame format`, the detector has not captured a supported source frame yet.
Model initialization waits for a frame, so `Model loaded` can stay `no` and `Model path` can stay `n/a` until capture
succeeds.

Open the OBS log and search for `invalid source frame layout for ONNX capture`. The log line includes the numeric
format, the OBS format name, the frame size and the plane line sizes.

Supported formats are RGBA, BGRA/BGRX, BGR3, Y800, NV12, I420, I422, I444, AYUV, I010, P010, YUY2, UYVY and YVYU. Try
switching the camera or source format to `NV12`, `YUY2`, `I420` or `BGRA`. For HDR or 10-bit output, use `I010` or
`P010` when possible.

## GPU Processing

**GPU (experimental)** is available only in the DirectML edition. The CPU edition shows
**GPU (not available in this package)** and cannot select it. A filter saved with GPU processing still loads in the
CPU edition and runs on the CPU; its Processing line reads
`Processing: CPU - GPU processing is not available in this package`.

With GPU processing, the **Processing** line names the selected GPU and the reason it was chosen:

- `OBS render GPU`: the GPU that OBS renders on.
- `high-performance GPU`: OBS renders on an integrated GPU, so the filter chose the discrete GPU. The discrete GPU
  stays awake while the filter runs.
- `default device 0`: no OBS adapter match was available, so DirectML's default device was used.

Search the OBS log for `DirectML GPU selection` to see the device ID and the candidate adapters.

**Starting** means the detection worker is creating or restarting a DirectML session. The first start on a GPU can
take much longer than later starts, and closing OBS waits for a start that is still in progress.

If DirectML cannot start, or inference still fails after one restart, the filter continues on the CPU. The status
reads `Status: Running - Detecting on the CPU (GPU fallback).`, the Processing line reads
`Processing: CPU - the GPU could not start` or `Processing: CPU - the GPU failed repeatedly`, and the GPU name is
cleared. To try DirectML again, change a detector setting, re-add the filter or restart OBS.

GPU processing lowers CPU load but does not improve framing. If OBS renders less smoothly with GPU processing, switch
Processing back to CPU.

## False Detections On Chairs, Bottles, Or Background Objects

The detector checks all YOLOX class scores before creating a person detection. It requires the person class score to
be strong enough and to be the best or near-best class, then applies the candidate floor and person-only NMS.

If false detections persist:

- Use `Balanced - YOLOX-Tiny` or `Accurate / Slower - YOLOX-S` instead of Nano.
- Raise New Subject Confidence so ByteTrack is more selective when creating new tracks.
- Raise Detector Candidate Floor (YOLOX / Advanced ByteTrack) slightly if weak boxes are entering the tracker.
- Use Subject Lock once the intended presenter or group is framed.

## Track IDs Change Too Often

Try these items:

- Set Tracking Algorithm to `ByteTrack`.
- Use Tracking Sensitivity `Balanced` first, then `Persistent` if people are briefly occluded or detections flicker.
- Lower Detector Candidate Floor (YOLOX / Advanced ByteTrack) so ByteTrack can use low-confidence detections for
  recovery.
- Avoid setting ByteTrack High Threshold, Low Threshold, New Subject Confidence, Match Threshold or Track Buffer Frames
  unless you need manual tuning. A value of `0` uses the selected sensitivity preset.
- If a new person is incorrectly attached to an existing ID, switch to `Conservative` or raise ByteTrack Match
  Threshold slightly.

## Subject Lock Does Not Behave As Expected

New Auto Framing filters start with `Lock Current Person`. Existing filters keep their mode, including `Off` for
filters saved by an earlier version that never chose a mode. To change it, open the filter properties and choose
`Off`, `Lock Current Person` or `Manual` under **Subject Lock Mode**.

- `Off` disables lock behavior.
- `Lock Current Person` waits for a moving person before it locks. In Presenter mode it locks only the person that
  `Off` would frame, once that person moves, so while you are framed, a smaller person moving elsewhere, such as someone
  on a screen, is not locked instead. A person who stays in one place is framed as with `Off` until they move. After one
  second without a firm match, the lock releases if someone else is clearly detected away from the locked box. It also
  releases if the lock lands on remembered scenery, or if a person at least 1.5 times larger than the locked person
  stays in one place beside them for three seconds. If the track is lost past its recovery window, the lock releases and
  waits for the next moving person.
- `Manual` waits for you to click `Lock Current Subject`.
- In Presenter mode, manual lock stores the current dominant presenter track ID.
- In Group mode, manual lock stores all current active track IDs.
- `Unlock Subject` clears the locked IDs. In `Lock Current Person` mode, it waits for the frame to become empty before
  locking again.

Subject Lock resets when the processing choice, the selected model or the tracking algorithm changes. Once locked, new
tracks are not created and other tracks are not sent to the crop controller. Automatic release applies only to
`Lock Current Person`; `Manual` keeps its lock until you unlock or reset it. In `Lock Current Person` mode, a lock set
with `Lock Current Subject` is released the same way, because the mode stays the same.

`Lock Current Person` compares sizes in the picture, so it has these limits:

- Someone who looks at least 1.5 times larger than you and stands still beside you for three seconds takes the framing.
  Use `Manual` when other people will stand close to the camera.
- If the lock is on a person on a screen who looks larger than about two thirds of your size, it is not handed back to
  you. Use `Manual`, or move the screen out of the picture.

The OBS log shows each automatic lock with its track ID, box in source pixels and confidence, and gives the reason for
each automatic release:

```text
[obs-auto-framing] subject lock acquired automatically; ids=3; candidates=1 tracks=2; frame=1920x1080; track 3 box=812,402,236,544 confidence=0.87
[obs-auto-framing] subject lock released automatically; reason=scenery; locked subject is on a spot marked as scenery; ids=3
```

| Reason | Meaning |
| --- | --- |
| `missing` | The track was lost past its recovery window. |
| `scenery` | The locked track was on a remembered scenery spot. |
| `weak` | The lock had no firm match for at least one second while someone else was clearly detected. |
| `larger` | Someone at least 1.5 times larger stayed in one place beside the locked person for three seconds. |

For `larger`, the locked person's size is their current box or its average over up to the last 10 seconds, whichever is
larger, so a presenter who is briefly covered keeps the lock. The framing then follows the person that `Off` would
frame, and the lock waits for that person to move.

## Lost Tracks Stay Too Long Or Vanish Too Quickly

ByteTrack holds recently active tracks briefly while detector confirmations are missing, slows prediction during that
hold, and lets low-confidence boxes update only existing, spatially matched tracks. Low-confidence boxes do not create
new tracks. If boxes linger after a person leaves, lower Track Buffer Frames or use `Conservative`. If IDs are lost
during brief occlusions, use `Persistent` or increase Track Buffer Frames.

The debug overlay shows active and lost counts plus per-track state labels: `NEW`, `TRK` and `LOST`.

## Bad Or Offset Detections

Bad boxes usually mean a preprocessing or model-output mismatch. Confirm the log reports the expected model and
tensor shape. For the bundled YOLOX models at 416, the input should be shaped like `1, 3, 416, 416`. Preprocessing
uses top-left letterbox placement: resized pixels start at `x=0, y=0`, with padding only on the bottom and right.

If boxes are consistently shifted, check that the source is not transformed before the filter in a way that changes
the frame dimensions.

## OBS Is Stuttering

Inference runs on a worker thread, but CPU inference can still compete with OBS for CPU time.

Try:

- Use `Balanced - YOLOX-Tiny`, the recommended model for CPU processing.
- If you choose `Accurate / Slower - YOLOX-S`, increase Detection Interval to around `300` ms.
- Increase Detection Interval to `200` to `500` ms, or use the `Low CPU` preset.
- Lower the source resolution or frame rate.
- Disable Debug Overlay after checking the setup.
- Close other CPU-heavy applications.
- In the DirectML edition, try GPU processing.

The top status area keeps the `Auto framing enabled`, Status, Processing, `Model loaded` and Performance lines
visible. Expand **Runtime Statistics** for the ONNX Runtime provider, detection age, tracker prediction, capture,
detections, tracks and the current crop. The `ONNX capture skip rate` on the Capture line is intentional capture throttling for
inference, not an OBS dropped-frame counter. If YOLOX-S inference is slow, Performance recommends switching to
YOLOX-Tiny or increasing Detection Interval.

The OBS log includes throttled detection counts, inference time, detection-result latency and stale detection-age
messages. Search for `detections=` to see whether inference time is too high, and for `performance` to compare
capture cost, inference cost, result latency and crop motion.

## Crop Micro-Stutter During Tracking

Small crop hitches can happen when detector results arrive below the OBS frame rate and the tracker corrects its
prediction with a delayed measurement. The filter smooths those corrections before moving the rendered crop, but the
log helps separate the causes.

Enable Debug Overlay briefly, then search the OBS log for `crop` and `performance`:

- `detection_latency_avg_ms` and `detection_latency_max_ms` show how old detector results are when they are used.
- `target_delta_*_px` shows how far the smoothed target crop moved per frame.
- `current_delta_*_px` shows how far the rendered crop moved per frame.
- `target_jump_recent`, `target_jump_raw_px` and `target_jump_limited_px` show whether a detector update caused a
  large target correction and how much smoothing limited it.

If `detection_latency_max_ms` is high, try a faster model, a longer Detection Interval, a lower source resolution, or
GPU processing in the DirectML edition. If latency is low but `target_jump_raw_px` is high, try a smoother preset,
lower Tracking Speed slightly, or use Subject Lock to avoid switching between nearby people.

## YOLOX-S Tracking Boxes Lag

`Accurate / Slower - YOLOX-S` is more accurate than Tiny in some scenes, but CPU inference can be slow enough that
detector results arrive below the OBS frame rate. If YOLOX-S boxes lag, use `Balanced - YOLOX-Tiny`, increase
Detection Interval to about `300` ms so prediction can carry the crop between results, or try GPU processing in the
DirectML edition.

## Detection Age Keeps Growing

Detection age is the time since the tracker accepted the last detector result. While the detection worker is
running, ByteTrack prediction keeps active tracks alive and does not mark them lost just because a result is late. If
detection age becomes stale, prediction slows and then holds the last predicted box to avoid drift.

If this happens often:

- Use the `Presenter Smooth`, `Group` or `Low CPU` preset.
- Use `Balanced - YOLOX-Tiny` instead of YOLOX-S.
- Increase Detection Interval to `200` to `500` ms.
- Lower the source resolution or frame rate.

## obs-websocket runtime status

Search the OBS log for these startup messages:

- `[obs-auto-framing] obs-websocket runtime status request registered (API version N).` The request is registered.
  Enable the WebSocket server in OBS and use its authentication to call it.
- `[obs-auto-framing] obs-websocket not available; runtime status request not registered.` The optional request could
  not be registered. The filter keeps working.

See the [runtime status API](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/obs_websocket_api.md) for the call format.

## Runtime Statistics

Expand **Runtime Statistics** and use **Refresh Runtime Status** before collecting diagnostics. Record the processing
and model state, inference time, detection age, detection interval, tracker state and counts, Subject Lock state and
the current crop. Brief occlusions may show a bounded hold, and compatible recently lost tracks can recover the same
ID. A longer loss ends the hold and returns the framing safely toward the full source.

On CPU-limited systems, use YOLOX-Tiny, increase Detection Interval, reduce the source resolution and avoid YOLOX-S.
The pending-frame slot stays bounded, so slower inference lowers the update rate instead of piling up work.

## Find And Read The OBS Log

In OBS, use:

```text
Help > Log Files > View Current Log
```

Search for:

```text
obs-auto-framing
```

Useful log lines include:

- the load message with the version and build label, and the filter registration;
- the processing choice and detector selection;
- the resolved model path, or the name of a missing model file;
- ONNX Runtime start success or failure, and `DirectML GPU selection` for GPU processing;
- input and output tensor shapes;
- each automatic subject lock and the reason for each automatic release;
- throttled detection counts and inference time;
- throttled `performance` lines with `capture_ms_avg`, `worker_convert_ms_avg`, `inference_ms`, `detections`,
  `detection_latency_*`, `onnx_capture_skip_fps` and the crop delta and jump fields;
- throttled crop rectangle logs when Debug Overlay is enabled.

Remove private details before sharing a log; see [SUPPORT.md](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/SUPPORT.md).

## Installer Is Refused

- Close OBS before install, upgrade, repair or uninstall. Silent mode returns a nonzero code when `obs64.exe` is
  running.
- Select the OBS folder containing `bin\64bit\obs64.exe`, not `bin\64bit` itself.
- Use a local standard, custom, portable or prepared OBS folder. UNC paths and mapped network drives are rejected
  before any file is written. Copy or install OBS to a local drive and select that folder.
- If a different `onnxruntime.dll`, or for the DirectML edition a different `DirectML.dll` or
  `onnxruntime_providers_shared.dll`, exists in `obs-plugins\64bit`, setup stops instead of replacing a runtime that
  another plugin may share. Use a separate OBS folder or review compatibility before a manual installation.
- If an expected plugin file is unknown or locally modified, setup names its relative path and stops before writing
  any file. It does not back up or overwrite unknown files. Files from the other edition's v0.3.0 or v0.3.1 ZIP count
  as unknown; see [Upgrades](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/install.md#upgrades).
- If setup reports that the version or edition does not match a supported installation, the installed version may be
  newer. Uninstall it before you install an older one.
- Repair reuses the previously selected OBS folder. If that folder moved or no longer contains
  `bin\64bit\obs64.exe`, browse to a valid folder or pass `/DIR=<valid root>` in silent mode.
- The installers are not code-signed. Windows SmartScreen may warn; check the `.sha256` file from the GitHub Release.

The uninstaller works only from the payload list compiled into it: 13 files for the CPU edition and 18 for the
DirectML edition. It logs and keeps files whose hash changed after installation and files that existed before
installation, including a shared runtime that was already there. If the installation record is invalid, it keeps
every payload file instead of attempting a partial cleanup. Manual ZIP installs must be removed by hand; see
[Uninstall](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/install.md#uninstall).

Installer builds require Inno Setup 6.7.3 or newer. RedirectionGuard is enabled as defense-in-depth; a
RedirectionGuard refusal may include Windows error 448 in the setup log.
