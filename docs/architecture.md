# Architecture

This document describes the current implementation. It is a guide to preserving behavior, not a proposal for a
redesign. Update it when shared-state ownership, locking, or pipeline generations change.

The source also contains an optional pose-composition path and an optional runtime-observation recorder. Public builds
keep both off. Where this document mentions pose, it describes the code's invariants: pose is auxiliary composition
data only and never creates, recovers, replaces, or changes tracker IDs.

## OBS lifecycle

Filter creation initializes settings, crop state, renderer state, and the worker. Update applies sanitized OBS
settings and resets affected pipeline state. `filter_video` validates and copies supported source planes; the
detection worker converts them to RGBA outside every lock before inference; `video_tick` consumes published
detections, advances tracking, and computes crop state; `video_render` applies the prepared crop only. Destroy stops
the worker, releases model and runtime resources, and clears state.

Sanitizing replaces a NaN numeric setting with its default before clamping; infinite values clamp to the range limits.

When ONNX detection is due and no captured frame is ready, the tick reports waiting for a frame only if no detection
has been processed since the last reset or the latest processed detection is older than the effective stale threshold.

All plugin-owned module and OBS callback boundaries contain C++ exceptions. Module load returns `false` on failure;
module unload returns normally; filter name and description use stable literals; defaults stop; width and height
return zero for null state; property callbacks return `false`; filter-video returns its input frame; and video-render
uses OBS pass-through. Property construction owns its partially built tree until successful return, and filter
construction starts owned threads only after ordinary allocating initialization. Destruction preserves stop,
notification, blocking join, renderer release, and deletion order. If an exceptional shutdown path cannot prove the
detection worker joined, it retains the filter instead of deleting state the worker could still reference.

Unexpected exceptions in update, video tick, filter-video, video-render, or a Subject Lock action permanently latch an
independent per-filter callback fault. The first worker-or-callback fault owns the single sanitized diagnostic. Either
fault invalidates the pipeline generation, disables capture, submission and result acceptance, keeps fault status
authoritative across settings updates, and forces render pass-through. Recovery requires filter recreation.

Module load checks ONNX Runtime's available-provider list once for `DmlExecutionProvider` in `obs_module_load`. The
query checks provider names without creating an environment or session. Module load saves the result before filter
registration, and properties callbacks only read it. If the query throws, a warning is logged and GPU remains
selectable. Presets carry no processing field, so applying one preserves the saved Processing choice.

## Reusable detection worker threads

Each filter owns a move-only `WorkerThreadPool::Handle` for one complete detection-worker-loop job. The module-wide
pool lends an idle OS thread or creates one if every existing thread is leased. The thread owns all detector
construction, inference, reset and destruction for that job, for every processing choice. Joining waits for the loop
and its callable captures to be destroyed, then releases the lease; it does not exit the OS thread. Publication gates,
settings generations, stop markers and fault latches remain fresh filter-owned state. Pool code owns no session or
frame cache. A returned or faulted job is not reused until its old handle is joined.

Idle threads park on a condition variable. There is no idle cap or shrink: capacity is bounded by the high-water
number of simultaneously live filter jobs, rather than by filter recreation count. The pool mutex protects only
admission, leases and lifecycle metadata. Dispatch and completion use separate narrow locks, never nested with the
pool mutex or filter locks. No pool lock is held while a job executes or while start or join waits for another
operation. Thread-creation and allocation failures propagate to the contained startup path. Job exceptions are
contained and classified with `WorkerFault`; a later job can reuse the thread.

`obs_module_unload_impl` calls `shutdown()` inside the module exception boundary, after OBS has destroyed filters.
Successful shutdown stops admission, wakes parked workers and joins all native threads; later starts throw a contained
startup failure. A running, starting or completed-but-unjoined lease makes shutdown return `false` without waiting or
changing admission. The module pool is heap-allocated and intentionally never destroyed: no static destructor may
terminate or join threads at DLL unload or process exit; `obs_module_unload` performs the explicit shutdown. OBS must
still destroy filters before unloading code.

## Frame pipeline

```mermaid
flowchart LR
    Capture["filter_video plane copy"] --> Pending["one bounded pending frame"]
    Pending --> Worker["worker conversion / inference"]
    Worker --> Results["published detections"]
    Results --> Tracker["tracker update / prediction"]
    Tracker --> Presenter["per-tick presenter state"]
    Presenter --> Crop["crop controller"]
    Crop --> Render["OBS render path"]
```

Before capture, `filter_video` reads a reacquisition and smoothed-inference snapshot under `reacquisition_mutex`
alone, releases it before taking another lock, and waits for the longer of the configured and effective detection
intervals. Reacquisition bursts cannot capture faster than the configured interval.

Frame capture validates the source layout and copies only active plane rows into an owned snapshot with byte offsets.
The detection worker swaps in that snapshot, then converts it to RGBA outside every lock before inference timing
begins. The converter uses SSE2 rows for I420, I422, I444, NV12, YUY2, UYVY and YVYU on MSVC x64 builds (excluding
ARM64EC) or when the compiler defines `__SSE2__`. Other targets and formats use scalar rows. Both paths produce
identical RGBA bytes; the tests check every 8-bit YUV triple through I444 and compare frame output across all 15
supported formats. The worker reuses its RGBA buffer across frames and owns one replaceable pending frame rather than
an unbounded queue. Detection results are published for the tick path, which updates or predicts ByteTrack or Simple
IoU state and produces a target crop. Rendering only uses prepared atomic crop values.

## Model path boundary

Configured model paths are UTF-8. On Windows, the ONNX session loader uses a strict UTF-8-to-UTF-16 boundary: empty
paths, embedded NUL bytes, and malformed encoding fail safely before session creation. The conversion preserves valid
path text without normalization or rewriting. On other platforms, ONNX Runtime receives the original UTF-8 path.

## ONNX tensor-contract boundary

A detector session becomes ready only after a portable contract check proves that the model has exactly one named
input and one named output, both are tensors with float32 elements, and every allocation-relevant dimension is
positive and bounded. Inputs are NCHW rank 4 with batch 1 and RGB channels 3. Width and height are each limited to
1280 pixels; the complete input is limited to 4,915,200 float elements and 19,660,800 bytes. The model-wide maximum
tensor rank is 4.

Only output layouts consumed by the parsers are accepted. YOLOX outputs are `[N, F]` or `[1, N, F]` with at least six
features. Output limits are 10,000 rows, 256 features per row, 1,000,000 float elements, and 4,000,000 bytes. All
signed-to-`int`/`size_t` conversions and shape and byte products are checked before use; parser buffers must equal
the validated shape product exactly.

The only supported dynamic sentinel is `-1` on an input axis. It resolves deterministically to batch 1, channels 3,
and the family default spatial size (416x416 for YOLOX). Other negative input dimensions are rejected. Any unresolved
output dimension is rejected during initialization, before `Session::Run`, so ONNX Runtime cannot allocate an
unbounded dynamic output for an accepted session.

After every run, the adapter again requires exactly one tensor, verifies float32 type, rechecks every signed
dimension and limit, compares the checked shape product with ONNX Runtime's element count, and requires the actual
shape to match the initialization contract. Shape logging, typed data access, vector reservation, and post-processing
occur only after that validation. A contract rejection leaves detection unavailable and produces no inference or
fallback. Contract diagnostics contain stable, sanitized reason codes and do not include model paths or tensor names.
The bundled YOLOX-Tiny model uses `[1,3,416,416]` to `[1,3549,85]`.

## ONNX Runtime session threading

`inference_provider.hpp` defines the processing-to-provider mapping, labels, diagnostics, and session plan.
`onnx_session_options.hpp` applies that plan to ONNX Runtime.

Sessions use the same threading settings for CPU and DirectML. The intra-op thread count is the reported hardware
concurrency clamped to 1–4, and the inter-op count is 1. ONNX Runtime stops spinning its session workers when the last
concurrent inference call returns, which reduces CPU use between inferences while retaining spinning during
inference.

On Windows, the inference worker requests High QoS on its first inference call, and sessions request High QoS for each
ONNX Runtime pool thread when it starts, with either execution provider. This helps sustain inference speed when OBS
is in the background. The request is scoped to those threads; Windows still selects the QoS for OBS's own threads. On
battery, the inference threads no longer drop to efficiency cores under the background power policy, which can
increase power use.

The `ONNX session threading` log line lists the session and provider, `intra_op`, `inter_op=1`, and
`force_spinning_stop=1`. On Windows it also includes `thread_qos=high`. If the inference caller cannot set its QoS,
the plugin logs one warning per process and that thread keeps the Windows default.

## ONNX Runtime environment

The plugin creates one ONNX Runtime environment and keeps it until module unload. Detector sessions, pose sessions
and the DirectML device query use it through `acquire_onnx_runtime_environment()`; no other code creates an
environment. With ONNX Runtime 1.24.4, creating an environment on one thread while another thread destroys one can
fail with a LoggingManager error, which would make a GPU detector fall back to CPU processing or a CPU detector fail
to start.

The first detection worker that needs ONNX Runtime creates the environment and logs
`ONNX Runtime environment created`. `ProcessWideResource` (`src/process_wide_resource.hpp`) serializes creation with
a leaf mutex that is held only while the environment is created or the holder is cleared, never during session
creation or inference. The environment is destroyed after that mutex is released. A failed creation leaves the
holder empty, so a later start retries. Each session holds its own reference, so the environment outlives every
session.

`obs_module_unload_impl` releases the holder's reference after the worker pool shuts down successfully and logs
`ONNX Runtime environment released`. Later acquisitions fail with a contained error and never create a new
environment. If shutdown fails, the environment is kept, as the pool is. The holder is heap-allocated and never
destroyed: no static destructor releases ONNX Runtime at DLL unload or process exit.

## DirectML GPU selection

The detection worker queries ONNX Runtime for DirectML devices before creating a DirectML detector session. Auto
matches the OBS video adapter index to the device's `DxgiAdapterNumber` in the OBS process. When the matched adapter
is known to be integrated and a known discrete device has a valid `device_id`, Auto selects the discrete device with
the lowest non-negative `DxgiHighPerformanceIndex`. Indexed devices take precedence, and ties follow the candidate
list order. This selection keeps the discrete GPU awake while the filter runs. Otherwise, Auto uses the matched OBS
adapter, or device 0 when no match is available. CPU sessions skip the device query.

Each detector build logs one `DirectML GPU selection` line with the device ID, reason and candidates. The Processing
line shows the GPU name and the reason: `high-performance GPU`, `OBS render GPU` or `default device 0`. Selection
relies on the device metadata that ONNX Runtime 1.24.4 reports; without it, the plugin falls back to device 0.

## Authority boundaries and priority

Detection produces candidates. ByteTrack or Simple IoU owns identity and continuity. Subject Lock constrains which
selected identity may control framing. The presenter state carries the selected track or group union into
composition; it has no authority over identity. Framing uses horizontal box velocity for the still-subject dead zone
and the movement lead. The crop controller produces the target crop; the renderer applies it.

The filter passes the detector result's capture time to ByteTrack. ByteTrack measures velocity between capture times,
and a capture gap over two seconds clears velocity. Predictions limit height and aspect to between half and twice the
last measurement. Each low-confidence match requires a detection height between half and twice the last measured
height. Holds, recovery windows and track ages use the tracking tick time. A detection that overlaps a detection
already used by a track in the same call by IoU above 0.50 starts no track, so near-identical boxes for one person do
not create a second track. If the last measurement was captured at least 500 ms before the result, an unmatched track
may take an unmatched high-confidence detection with IoU at least 0.10 or a centre distance of at most 0.55 of the
larger height. Its height must be within a factor of 1.5 of the track's last measured height.

Priority is: (1) person detection, (2) reacquisition, (3) tracking continuity, (4) optional pose inference, and (5)
diagnostics and logging. Diagnostics cannot wait for queue space and have no authority over earlier stages.

## Subject Lock

Lock Current Person applies the auto-lock rules only in Auto-lock mode. A ByteTrack update is firm when the matched
detection reaches the tracker's high-confidence threshold, the track has no missed frames, and the update did not use
low-confidence matching. A firm box counts as movement when its intersection over union (IoU) with the track's anchor
falls below 0.6. The update moves the anchor and records the movement time. Acquisition requires a currently firm
track that moved within the last three seconds and is not on marked scenery. In Presenter mode only the track that Lock
Off would frame (`select_presenter_track` over all returned tracks) is locked, and only while it is such a candidate.
Group mode locks every candidate. Before acquisition, the crop uses the same eligible tracks as Lock Off. Prediction
calls can maintain an existing lock.

A firm detection joins a remembered spot if its IoU with the spot's box reaches 0.6. A gap over 1.5 seconds restarts
the spot's presence timer. While the lock is firm, a detection that persists beside it for at least one second marks
a scenery spot. A detection beside the lock has IoU at most 0.10 with the locked box. A locked box that overlaps
marked scenery by IoU of at least 0.6 releases the lock. The lock also releases after at least one second without a
firm match if a detection reaches the tracker's new-track confidence threshold beside the lock and lies outside
marked scenery.

A firm detection beside the lock whose area is at least 1.5 times the locked area releases the lock (`larger`) once it
has stayed in place for three seconds. The locked area is the largest locked box's area now or its running average,
whichever is larger. The average updates when a locked track is firm and weights each update by the time since the
previous one. It starts as the mean since the lock and covers about the last 10 seconds after that. Every release and
reset clears it. Only the largest such detection is timed. Its timer restarts when its IoU with the box where it settled
falls below 0.6 or when it is unseen for more than 1.5 seconds. It is checked only on updates that return a locked track,
after the scenery check and before the weak check, and marked scenery does not exclude it. This release clears the spot
memory, which was learned beside the released lock, and keeps the track motion memory.

The lost-lock release runs strictly after the 2.2-second locked recovery window. The 32 track and 64 spot memory
bounds apply across automatic releases. Entries expire after more than ten seconds unseen. Explicit lock and unlock,
Lock Off and tracker resets clear rule memory. Off, Manual and the tracker retain their existing behaviour.

New OBS filters start with Lock Current Person. Every save writes `subject_lock_default_revision` with value `1`. At
load time, a filter with neither a saved revision nor a saved Subject Lock mode gets an explicit `off` to preserve its
prior behaviour. A filter with a saved mode keeps that mode. Presets leave Subject Lock mode alone, and
`AutoFramingSettings` still defaults to Off.

## Operator framing

Detection, tracking and Subject Lock continue while Paused or Wide. Paused holds the displayed crop, including through
pipeline resets. If the source changes size or aspect so the held crop no longer fits, the crop is refitted inside the
new frame at the source aspect. Wide targets the full frame at the same Tracking Speed as presenter framing. On return
to presenter framing, motion starts at the displayed crop. Turning Auto Framing off clears the operator mode.

During Tracking, if published detections keep arriving with a captured frame size that differs from the filter target
for at least one second, the video tick sends a no-subject state to the crop controller so it moves to the full frame
at Tracking Speed. The first matching result clears the guard, and the tick publishes the guard's mismatch kind (none,
size or swapped) for the Framing properties line when it changes. Swapped sizes, which a source rotated by 90 or 270
degrees produces, name rotated video on that line instead of filter order; the crop behaviour is the same. A
180-degree rotation keeps the size and is not detected.

## Shared state and locks

| State | Protection and purpose |
| --- | --- |
| Settings transition | `settings_transition` serializes complete update transitions against video-tick state processing and submission. The callback lock order begins transition, then settings. After releasing settings, existing narrow owner ordering is preserved, including latest-frame before worker during pending-frame transfer. The worker never acquires this guard. |
| Settings | `settings_mutex` protects the current sanitized configuration. |
| Operator framing | Each filter has an atomic framing state. Hotkey and button commands update it without taking pipeline locks. The video tick applies the state under `tracking_mutex` and publishes it with the rendered crop under `runtime_mutex`. |
| Reusable detection threads | A module-wide `WorkerThreadPool` owns native threads. Its metadata mutex is never nested with filter, job-completion, or per-thread dispatch locks, and is never held during a job, native thread creation or join, or a job-completion wait. Pool admission and release occur outside all filter locks. |
| Worker and pending frame | `worker_mutex` plus condition variable protects worker lifecycle, one pending plane snapshot and settings snapshot, the pending generation (conversion occurs on the worker outside locks), and coalesced session-reset control. |
| Latest captured frame | `latest_frame_mutex` protects the most recent owned source-plane snapshot, without RGBA conversion, and the time the latest source frame reached capture scheduling. The tick shows the waiting status only when that time and the latest processed detection are both older than the stale threshold. After applying its detection result, a later tick that finds the waiting status no longer due puts back the Running status it replaced, if the waiting status still shows. Only video_tick keeps the replaced status. |
| Detector sessions | The detection worker exclusively owns the sessions and their applied signatures. Callbacks use independent atomic readiness plus runtime snapshots and never dereference, reset, or wait behind a session. |
| ONNX Runtime environment | `ProcessWideResource` owns a leaf mutex: no other lock is taken while it is held. It covers only creating the shared environment and clearing the holder; session creation, inference and the environment's destruction run outside it. |
| Published detections | `detection_result_mutex` protects latest detections, their captured frame size, and their timestamp. |
| Tracking and crop selection | `tracking_mutex` protects trackers, tracks, Subject Lock (`src/subject_lock.hpp`), the crop controller and the pose stabilizer. The per-tick presenter state is built under it and is not retained as filter state. Auto mode releases a non-empty lost lock strictly after the tracker's locked recovery window, measured from loss after the occlusion hold, and leaves auto-lock armed for a later tick. Manual and Off do not auto-release; release logging runs after this lock is released. |
| Presenter motion estimator | Filter-owned `PresenterMotionEstimator`, used and reset only under `tracking_mutex`, with reset alongside every crop-controller reset. It estimates single-track box centre and size velocity in px/s with a 0.25 s time constant; first samples and identity changes are invalid. |
| Steady crop target | `CropController` owns trivially copyable `CropSteadyState` and uses it only under `tracking_mutex`. Reset, invalid source, no subject, a non-Headroom/Tight preset, a non-single-track subject and a changed track ID clear it. |
| Reacquisition | `reacquisition_mutex` protects adaptive reacquisition timing and state and smoothed inference. `filter_video` reads an independent snapshot and waits for the longer configured or effective interval; bursts remain limited to the configured interval. Recovery preserves its timer between results, restarts on a renewed request or non-confirming result, and returns to Stable only on a confirming result after both recovery and minimum-burst durations. In Presenter mode, only a low-confidence update of the presenter track or a locked track requests reacquisition or blocks a confirmation; in Group mode, any track's update does. |
| Replay capture | The filter owns `crop_update_sequence` and the tracker-call counters and uses them only under `tracking_mutex`. The snapshots they capture serve the optional runtime-observation recorder and add no lock. |
| Pose timing | `PoseTimingState` owns its own mutex for timestamps and smoothed timing snapshots. It is never held while acquiring detector, tracking, or runtime locks, loading a model, or running inference. |
| Runtime, debug, performance | `runtime_mutex`, `debug_mutex`, and `performance_mutex` protect independently consumed diagnostics. With the overlay off, video_tick builds no debug data and takes no debug lock, except once to clear published data when the overlay turns off. To publish Subject Lock state, video_tick takes `runtime_mutex` while holding `tracking_mutex`; no path takes them in the reverse order. |

Create and update callbacks in public builds normalize settings saved by a development build (see
[Packaging boundary](#packaging-boundary)) and write them back to OBS before taking plugin locks. In update this
precedes the settings transition guard. The worker uses settings snapshots.

The lock-order policy is snapshot-first: acquire one narrow lock, copy the state needed, release it, then perform
expensive work or acquire another narrow lock. Do not introduce broad nested locking. Reset paths take their narrow
locks sequentially rather than retaining one while taking another.

## WebSocket runtime status

At module post-load, Auto Framing looks up obs-websocket's optional vendor interface through OBS proc handlers and
registers one read-only request ([runtime status API](obs_websocket_api.md)). The module uses no obs-websocket code or
link-time dependency.

The callback runs on obs-websocket's thread. It holds strong OBS source and filter references during lookup, verifies
the filter ID and copies the existing runtime snapshot through `runtime_info_for`. That snapshot uses only
`runtime_mutex`. The callback releases the references before serializing the response and takes no worker, detector
or tracking locks.

The video tick publishes crop dimensions and two per-instance counters. It counts each consumed detection result and
the subset that updates the high-confidence confirmation timestamp. Settings changes and pipeline resets preserve the
counters.

Unload marks the adapter as shutting down at entry. The callback returns a shutdown error before accessing a filter.
Unload makes no unregister call because obs-websocket may already have unloaded.

## Generations and stale work

`pipeline_generation` increments with release/acquire ordering when a setting or reset invalidates pending work. A
dedicated callback transition guard keeps the new generation unavailable to video tick until callback-owned state is
reset, the pending slot is invalidated, and the matching worker control is installed. It also serializes overlapping
updates so an older transition cannot write after a newer transition. Settings and their generation are submitted as
one snapshot, and submission rechecks readiness, current generation, reset compatibility, fault, stop, and
bounded-slot state under the worker lock. Callback resets clear published state, coalesce the strongest worker action,
notify the worker, and return without waiting for construction, inference, or session destruction. The worker observes
controls even without a frame and applies them after any active operation returns. A short publication gate, never
held during model work, prevents obsolete construction, detector results, metrics, or status from becoming
authoritative. Sessions and signatures are destroyed exactly once by the worker before its job handle joins; the
pooled OS thread remains parked for reuse.

The detection worker and operational callbacks have independent permanent per-filter atomic fault latches. A
contained worker, thread-start, or operational callback exception clears detector availability and worker-busy state,
increments the pipeline generation, rejects capture, submission and result consumption, and makes rendering pass
through the OBS filter path. Low-level latches take no pipeline mutexes and perform no diagnostic allocation; the first
worker-or-callback fault owns one sanitized diagnostic published later through a contained callback. Recreating the
filter is required to retry. Later OBS settings changes remain persisted for a replacement filter but cannot overwrite
fault status on the affected instance.

## Terminal worker cancellation

Terminal shutdown is separate from settings-reset generations. A filter-owned cancellation coordinator has a monotonic
atomic stop marker and a narrow mutex-protected active-operation slot. Each `Session::Run` owns a fresh
`Ort::RunOptions` through a shared cancellation target. Move-only registration keeps that target alive until both
inference unregistration and any concurrent cancellation call have finished, without exposing a raw run-options
pointer. The ONNX adapter calls `SetTerminate()` on the exact registered options from the shutdown thread and contains
any exception from that API. Run options are not reused.

Shutdown marks stop first, serializes with an already-entered settings transition, invalidates the publication
generation, clears pending frames, reset controls, captured frames, and published detections, disables busy and
readiness state, then cancels the active operation and wakes an idle worker. Preprocessing and postprocessing loops
also check the stop marker at bounded points. Cancelled work cannot publish detections, timing, metrics, readiness, or
normal status. The worker unwinds and destroys its sessions on its own thread; destruction joins that job before
releasing any filter-owned state. Expected terminal cancellation is not a worker fault.

`RunOptions` termination does not interrupt model-path resolution, ONNX session or provider construction, or session
destruction, so terminal join may still wait for those worker-owned operations to return. Closing OBS during a
DirectML session start therefore waits for the start to finish.

## Failure behavior

- A missing person model leaves detection unavailable and causes safe no-target behavior.
- The detection worker owns DirectML recovery and publishes **Starting** during initial session construction or a
  rebuild. If DirectML cannot start with a model present, it builds a CPU detector. Missing models and rejected model
  contracts retain their existing status.
- Three consecutive DirectML inference failures trigger one rebuild. A successful inference clears the failure streak.
  If the rebuild cannot start or the rebuilt session fails three times consecutively, the worker switches to CPU until
  the detector signature changes or the filter is recreated. CPU inference errors keep their existing behavior. The
  first ONNX inference failure is logged immediately, then at most once every 10 seconds with the suppressed count.
- Invalid tensor shapes or data and unsupported source frames are rejected before unsafe access.
- Stale detections and results are ignored through timestamps and generations.
- Renderer failure falls back through the OBS filter path rather than invoking inference from render.

## Packaging boundary

Public packages use YOLOX-Tiny by default and offer only YOLOX detector models. The CPU package uses ONNX Runtime CPU;
the DirectML package adds the DirectML runtime for the experimental GPU choice. New filters default to CPU processing
in both packages.

Public builds keep pose framing off. If a scene collection saved by a development build carries choices that public
builds do not offer, the filter replaces them when it loads: a development-only preset becomes Presenter Smooth, other
model choices become YOLOX Balanced Tiny, and Pose Auto becomes Off. The filter saves these changes and logs the changed
values with paths omitted.

Packages use explicit allowlists. Generated models, build trees, staging folders, installers, archives, and checksums
are release artifacts, never source files.
