# OBS Runtime Test Plan

This plan checks `obs-auto-framing` inside a real OBS runtime after the CMake build succeeds. It is a manual plan:
record which cases were run, on which OBS version, edition and hardware, and do not report a case as passed unless it
was performed.

## Install

Build the plugin first:

```powershell
.\scripts\start_clean_project_shell.ps1 -Command "cmake --build --preset windows-x64 --config RelWithDebInfo"
```

Install into an OBS runtime folder:

```powershell
.\scripts\install_to_obs.ps1 -PluginBuildDir .\build_x64\bin\RelWithDebInfo -ObsRuntimeRoot C:\src\obs-studio\build_x64\rundir\RelWithDebInfo
```

Start OBS from that runtime folder so it can find the copied plugin, data files and DLLs. To test release packages,
install them into a disposable portable OBS folder instead; see [installation](install.md).

## Test Cases

1. Plugin loading
   - Launch OBS.
   - Open the OBS log.
   - Confirm the `[obs-auto-framing] loaded (version ...)` line and the Auto Framing filter registration.
   - Confirm there are no missing DLL, model or `crop.effect` errors.

2. Add the filter
   - Add a webcam or video source.
   - Open Filters for the source.
   - Add `Auto Framing`.
   - Confirm the filter appears, the source still renders, and the new filter shows `Presenter Smooth`, Processing
     `CPU` and Subject Lock Mode `Lock Current Person`.

3. CPU detection
   - Set Processing to `CPU`.
   - Set Detection Model to `Balanced - YOLOX-Tiny`.
   - Leave Custom Model Path empty to test the plugin data-path lookup.
   - Confirm the log shows the resolved `yolox_tiny.onnx` path, ONNX Runtime start success and tensor shapes.
   - Stand in front of the webcam or play a video with people.
   - Enable Debug Overlay and confirm detection boxes appear.

4. GPU processing (DirectML edition only)
   - Set Processing to `GPU (experimental)`.
   - Confirm the status shows `Starting` and then `Running`, and the Processing line names a GPU and its selection
     reason.
   - Confirm the log shows `DirectML GPU selection`.
   - In the CPU edition, confirm the entry reads `GPU (not available in this package)` and cannot be selected.

5. Presenter mode
   - Set Tracking Algorithm to `ByteTrack`.
   - Set Tracking Sensitivity to `Balanced`.
   - Set Tracking Mode to `Presenter`.
   - Move one person across the camera.
   - Confirm the crop follows smoothly without jumping.
   - Confirm the debug overlay shows the tracker algorithm, track ID, track state and confidence.
   - Confirm the crop stays inside the source and within the Minimum Zoom and Max Zoom range.

6. Group mode
   - Set Tracking Mode to `Group`.
   - Put two or more people in frame.
   - Confirm the target crop expands to include all active tracks.
   - Confirm lost or weak detections do not cause sudden large crop changes.

7. ByteTrack low-confidence recovery
   - Use CPU detection with Debug Overlay enabled.
   - Lower Detector Candidate Floor (YOLOX / Advanced ByteTrack) below the ByteTrack Low Threshold preset, or leave
     both at their defaults.
   - Partially occlude the person or move through poor lighting until confidence visibly dips.
   - Confirm a briefly low-confidence detection keeps the same track ID instead of creating a new one.
   - Confirm the status fields show active and lost track counts.

8. Model switching
   - Switch Detection Model between `Fast - YOLOX-Nano`, `Balanced - YOLOX-Tiny` and `Accurate / Slower - YOLOX-S` if
     those files are installed.
   - Confirm the runtime Detection model and Model path fields update after **Refresh Runtime Status**.
   - Set Detection Model to `Custom ONNX`, select a valid model path, and confirm it loads.
   - Confirm OBS does not crash if a selected model file is missing; the status should show `Model missing`, and the OBS
     log should have one `detector model missing` warning that names the file.

9. Manual Subject Lock in Presenter mode
   - Set Tracking Mode to `Presenter`.
   - Set Subject Lock Mode to `Off`, stand one person in frame, then click `Lock Current Subject`.
   - Confirm the status shows Manual-style lock behavior and lists the locked track ID.
   - Click `Unlock Subject`.
   - Set Subject Lock Mode to `Manual`.
   - Stand one person in frame, wait for a stable track ID, then click `Lock Current Subject`.
   - Add another person or move an object into frame.
   - Confirm the crop stays on the locked track ID and new detections do not become crop targets.
   - Click `Unlock Subject` and confirm new subjects can become targets again.

10. Lock Current Person
    - Open a scene collection saved by v0.2.0 and confirm a filter that never chose a Subject Lock mode still shows
      `Off`.
    - Add a new Auto Framing filter and confirm its Subject Lock Mode shows `Lock Current Person`.
    - Restart OBS and confirm both filters keep their modes.
    - Set Subject Lock Mode to `Lock Current Person`.
    - Start with an empty frame, then have one person enter and move.
    - Confirm the status changes from waiting to locked and the crop stays on that person if another person enters.
    - Leave the frame for more than five seconds and come back; confirm the lost lock releases and framing resumes on
      whoever moves into the frame first.
    - Confirm the OBS log has a `subject lock acquired automatically` line for each automatic lock and a
      `subject lock released automatically; reason=missing` line for the release.
    - Sit still with a smaller person moving in view, for example on a screen, then move; confirm the lock takes you, not
      the smaller person.
    - If the lock is on a clearly smaller person, stay still in view; confirm a
      `subject lock released automatically; reason=larger` line within a few seconds and that the framing returns to you.
      To cause that lock with a person on a screen, keep the video playing, cover the camera for 15 seconds, uncover it
      from outside the picture, and wait until the framing has stayed on the person on the screen for 30 seconds before
      you sit down.
    - Click `Unlock Subject`; confirm it does not relock until the frame has gone empty and a subject appears again.

11. Group lock
    - Set Tracking Mode to `Group`.
    - Put two or more people in frame.
    - Set Subject Lock Mode to `Manual` and click `Lock Current Subject`.
    - Confirm the status lists multiple locked IDs and the crop tracks only that group.
    - Add another person and confirm they are ignored until unlock.

12. Tracker switching
    - Switch Tracking Algorithm between `ByteTrack` and `Simple IoU` while the source is live.
    - Confirm OBS does not crash or freeze.
    - Confirm track IDs reset cleanly and the Tracker field updates after reopening the properties window.
    - Confirm Subject Lock resets when the tracking algorithm changes.

13. Framing controls and hotkeys
    - Click **Pause framing**; confirm the Framing line reads `Framing: Paused - holding the shot` and the crop holds.
    - Click **Resume framing**; confirm the crop glides back to the presenter.
    - Click **Return to wide shot**; confirm the crop moves to the full frame and the Framing line reads
      `Framing: Wide shot`.
    - Click **Back to presenter**; confirm the crop glides back to the presenter.
    - Bind the Pause / Resume pair to one key in **Settings → Hotkeys** and confirm it toggles.

14. Auto Framing switch and frame-size guard
    - Turn Auto Framing off; confirm the source shows the full frame, the Framing line reads
      `Framing: Off - Auto Framing is turned off`, and the status says `Auto framing disabled.`
    - Turn it back on; confirm detection and tracking resume.
    - Add a Crop/Pad filter above Auto Framing; within about a second, confirm the Framing line asks to move Auto
      Framing above filters that crop or scale the source and the crop holds the full frame. Remove the Crop/Pad
      filter and confirm tracking resumes.

15. Lost-subject behavior
    - With CPU detection, leave the frame or cover the camera.
    - Confirm detections drop to zero.
    - Confirm the ByteTrack lost count rises briefly and then returns to zero after the configured buffer.
    - Confirm the crop eases back to the full frame.
    - Confirm OBS does not freeze or crash.

16. Debug overlay toggle
    - Enable and disable Debug Overlay while the source is live.
    - Confirm boxes, IDs, states, confidence values, the tracker summary, the Subject Lock status, the current crop,
      the target crop and the dead-zone outlines disappear when disabled.

17. Runtime status request (optional)
    - Enable the obs-websocket server with authentication.
    - Confirm the log shows `obs-websocket runtime status request registered`.
    - Call `get_runtime_status` for the source as described in [the runtime status API](obs_websocket_api.md) and
      confirm `ok` is true and the fields match Runtime Statistics.

18. 10-minute stability test
    - Run CPU detection for 10 minutes on webcam or video input, and repeat with GPU processing in the DirectML
      edition.
    - Watch OBS CPU usage and frame rendering.
    - Confirm the OBS log is not flooded.
    - Confirm no crashes, stalls or obvious memory growth.
    - Close OBS and confirm it exits normally.

## Pass Criteria

- OBS launches without plugin load errors.
- `Auto Framing` appears as a video filter.
- CPU processing loads YOLOX-Tiny by default, and GPU processing starts or falls back to the CPU with a clear reason.
- Real person detections appear in the debug overlay.
- Presenter and Group modes behave differently and correctly.
- Subject Lock prevents new detections from becoming crop targets after lock.
- Framing controls, hotkeys and the Framing line agree.
- Failure cases show clear status text and log messages without crashing OBS.
