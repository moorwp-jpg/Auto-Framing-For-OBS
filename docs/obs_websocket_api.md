# Auto Framing runtime status over obs-websocket

External tools can read one Auto Framing filter's runtime state through obs-websocket. The request only reads state;
it never changes settings.

Enable the WebSocket server in OBS (**Tools → WebSocket Server Settings**). Clients use the server's own
authentication and permissions. Keep authentication on: obs-websocket listens on every network interface while its
server is enabled. Auto Framing For OBS bundles no obs-websocket code.

When OBS loads the plugin, the log shows one of these lines:

- `[obs-auto-framing] obs-websocket runtime status request registered (API version N).`
- `[obs-auto-framing] obs-websocket not available; runtime status request not registered.` The filter keeps working
  without the request.

## Request

Use the obs-websocket v5 `CallVendorRequest` request. Set `vendorName` to `obs-auto-framing` and `requestType` to
`get_runtime_status`.

```json
{
  "vendorName": "obs-auto-framing",
  "requestType": "get_runtime_status",
  "requestData": {
    "source_name": "Camera",
    "filter_name": "Auto Framing"
  }
}
```

`source_name` is a required, non-empty string. `filter_name` is an optional string. Omit it to choose the only Auto
Framing filter on the named source. Supply it if the source has more than one Auto Framing filter.

Read the result in `responseData`. Check its `ok` field even when the outer obs-websocket call succeeds. The schema
starts at version 1. Minor revisions may add fields. Breaking changes increment `schema_version`. Optional fields are
omitted when they have no value; the response never contains JSON `null`.

## Success fields

| Field | Type | Meaning |
| --- | --- | --- |
| `ok` | Boolean | Always true for success. |
| `schema_version` | Integer | 1. |
| `plugin_version` | String | Version and build identity, as shown in Runtime Statistics. |
| `timestamp_ns` | Integer | OBS monotonic clock at snapshot time, in nanoseconds. |
| `source_name`, `filter_name` | String | The selected source and filter names. |
| `filter_enabled` | Boolean | OBS's enabled state for the filter. |
| `auto_framing_enabled` | Boolean | The filter's Auto Framing setting. |
| `operator_state` | String | `tracking` follows the presenter, `paused` holds the crop, and `wide` moves to or holds the full frame. With Auto Framing off, this field is `tracking`. |
| `status` | String | `running`, `starting`, `no_frame_yet`, `disabled`, `detector_unavailable`, `model_missing`, `error` or `fault`. |
| `status_text` | String | Status detail from Runtime Statistics. If the text would expose a file path, a generic message points to Runtime Statistics in OBS instead. |
| `processing` | Object | Processing choice, provider and fallback. |
| `detection` | Object | Detection state, timing and counters. |
| `tracking` | Object | Track counts, tracking, reacquisition and lock state. |
| `crop` | Object | Rendered crop as fractions of the source frame. In `paused`, this is the held shot. |
| `source` | Object | Frame size in pixels. |

While the frame-size guard is active in Tracking, whether for filter order or rotated video, `crop` reports the
rendered crop as it moves to and holds the full frame, and `operator_state` remains `tracking`.

Source and filter names are echoed exactly as OBS reports them. This also applies to filter names in
`ambiguous_filter` responses.

### Processing

| Field | Type | Meaning |
| --- | --- | --- |
| `choice` | String | `cpu` or `gpu`. Development builds can also report `mock`. |
| `provider` | String | `cpu`, `directml` or `none`. A GPU fallback reports `cpu`. |
| `fallback` | String | `none`, `start_failure` or `repeated_failures`. |
| `gpu_name` | String | Selected GPU name, or an empty string when unavailable. |

### Detection

| Field | Type | Meaning |
| --- | --- | --- |
| `detected` | Boolean | True only when status is `running` and the most recent high-confidence confirmation is at most the larger of 500 ms and twice the effective interval old. |
| `candidate_count` | Integer | Detector candidates above the detector candidate floor in the latest result, including ByteTrack candidates. This counts candidates, not people. |
| `age_ms` | Number, optional | Time since the last processed detection result in milliseconds. Omitted when no detection result has been processed since the last reset. |
| `high_confidence_age_ms` | Number, optional | Time since the last high-confidence confirmation in milliseconds. Omitted when no high-confidence confirmation exists. |
| `inference_ms` | Number | Latest inference time in milliseconds. |
| `interval_ms` | Integer | Effective detection interval in milliseconds. |
| `results_total` | Integer | Consumed detection results over this filter instance's lifetime. |
| `confirmed_results_total` | Integer | Consumed results that yielded a high-confidence confirmation over this instance's lifetime. |

To compute results per second, divide the change in the appropriate counter by the elapsed seconds between
snapshots. Settings and pipeline resets preserve both counters. A recreated filter starts a new count.

### Tracking, crop and frame size

| Field | Type | Meaning |
| --- | --- | --- |
| `tracking.active_tracks`, `tracking.lost_tracks` | Integer | Counts of active and lost tracks. |
| `tracking.tracker_state` | String | `detecting`, `predicting` or `prediction_guarded`. |
| `tracking.reacquisition_state` | String | `stable`, `uncertain`, `reacquiring` or `occlusion_hold`. |
| `tracking.subject_lock` | String | `off`, `auto_lock_first_subject` (shown as Lock Current Person in the filter dialog) or `manual`. |
| `tracking.subject_locked` | Boolean | Whether at least one track is locked. |
| `crop.x`, `crop.y`, `crop.width`, `crop.height` | Number | Top-left origin and size, normalized by source width and height. |
| `source.width`, `source.height` | Integer | Source frame dimensions in pixels. |

Until both source dimensions are at least 2 pixels, `source` reports 0 by 0 and `crop` reports the full frame with
`x` and `y` set to 0 and `width` and `height` set to 1.

## Errors

Errors contain `ok: false`, `schema_version: 1`, an `error` string and a human-readable `message` string.

| Error | Meaning |
| --- | --- |
| `missing_source_name` | No non-empty source name string was supplied. |
| `source_not_found` | The named OBS source was unavailable. |
| `filter_not_found` | No filter matched the request. |
| `ambiguous_filter` | More than one Auto Framing filter matches. The extra `filters` field is an array of objects with a `name` string for each match. |
| `not_auto_framing_filter` | The supplied name belongs to another kind of filter. |
| `filter_not_ready` | The filter's runtime status is unavailable. |
| `shutting_down` | The module has begun unloading. |
