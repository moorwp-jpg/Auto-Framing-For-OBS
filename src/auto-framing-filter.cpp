#include "build_metadata.hpp"
#include "callback_exception_containment.hpp"
#include "crop_controller.hpp"
#include "presenter_state.hpp"
#include "subject_lock.hpp"
#include "crop_renderer.hpp"
#include "detector.hpp"
#include "directml_device_query.hpp"
#include "directml_fallback.hpp"
#include "frame_pipeline.hpp"
#include "frame_size_guard.hpp"
#include "inference_provider.hpp"
#include "onnx_person_detector.hpp"
#include "onnx_pose_estimator.hpp"
#include "obs_websocket_status.hpp"
#include "pose_scheduling.hpp"
#include "pose_stabilizer.hpp"
#include "pose_timing.hpp"
#include "processing_presentation.hpp"
#include "runtime_observation.hpp"
#include "settings.hpp"
#include "source_frame_layout.hpp"
#include "tracker.hpp"
#include "tracker/bytetrack_tracker.hpp"
#include "worker_fault_containment.hpp"
#include "worker_session_ownership.hpp"
#include "worker_thread_pool.hpp"
#include "yuv.hpp"

#include <obs-module.h>
#include <util/platform.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace autoframing {
namespace {

// Module load sets this before registering the source and properties callbacks only read it.
bool directml_available_for_processing = true;

struct RuntimeInfo {
    bool auto_framing_enabled = true;
    FramingState operator_state = FramingState::Tracking;
    RuntimeStatus status = RuntimeStatus::NoFrameYet;
    std::string status_detail = "Waiting for source video.";
    bool faulted = false;
    DetectorBackend detector_backend = DetectorBackend::Mock;
    std::string detector_gpu;
    std::string detector_gpu_name;
    DirectMlFallbackReason detector_fallback_reason = DirectMlFallbackReason::None;
    ModelFamily model_family = ModelFamily::YoloX;
    DetectorModelQuality detector_model_quality = DetectorModelQuality::BalancedTiny;
    std::string model_path;
    bool model_loaded = false;
    TrackingAlgorithm tracking_algorithm = TrackingAlgorithm::ByteTrack;
    SubjectLockMode subject_lock_mode = SubjectLockMode::Off;
    std::vector<int> locked_track_ids;
    bool subject_lock_lost = false;
    size_t ignored_detection_count = 0;
    double last_inference_ms = 0.0;
    size_t last_detection_count = 0;
    uint64_t last_consumed_ns = 0;
    uint64_t results_total = 0;
    uint64_t confirmed_results_total = 0;
    double capture_fps = 0.0;
    double detection_submit_fps = 0.0;
    double onnx_capture_skip_fps = 0.0;
    double capture_ms_avg = 0.0;
    double detection_result_latency_avg_ms = 0.0;
    double detection_result_latency_max_ms = 0.0;
    std::string capture_source_format = "n/a";
    uint32_t capture_source_width = 0;
    uint32_t capture_source_height = 0;
    uint64_t last_detection_timestamp_ns = 0;
    double detection_age_ms = 0.0;
    uint32_t detection_interval_ms = default_settings().detection_interval_ms;
    uint32_t effective_detection_interval_ms = default_settings().detection_interval_ms;
    uint32_t burst_target_interval_ms = 0;
    double smoothed_inference_ms = 0.0;
    bool inference_budget_limited = false;
    ReacquisitionState reacquisition_state = ReacquisitionState::Stable;
    std::string reacquisition_reason = "stable tracking";
    uint64_t last_high_confidence_confirmation_ns = 0;
    uint32_t time_since_high_confidence_confirmation_ms = 0;
    float detector_candidate_floor = 0.0f;
    uint32_t reacquisition_last_duration_ms = 0;
    uint32_t reacquisition_success_count = 0;
    uint32_t reacquisition_failure_count = 0;
    TrackerRuntimeState tracker_runtime_state = TrackerRuntimeState::Predicting;
    size_t active_track_count = 0;
    size_t lost_track_count = 0;
    float active_track_confidence = 0.0f;
    TrackerDiagnostics tracker_diagnostics;
    Rect current_crop;
    uint32_t source_width = 0;
    uint32_t source_height = 0;
    PoseFramingMode pose_framing_mode = PoseFramingMode::Off;
    std::string pose_state = "inactive";
    std::string pose_model_path;
    bool pose_model_loaded = false;
    double last_pose_inference_ms = 0.0;
    double smoothed_pose_inference_ms = 0.0;
    uint32_t pose_configured_interval_ms = default_settings().pose_interval_ms;
    uint32_t pose_effective_interval_ms = default_settings().pose_interval_ms;
    size_t pose_instances = 0;
    int pose_associated_track_id = -1;
    uint32_t pose_acquisition_count = 0;
    uint32_t pose_hold_age_ms = 0;
    double pose_result_age_ms = 0.0;
    std::string pose_anchor_method = "track box fallback";
    std::string pose_reason = "inactive";
};

constexpr uint64_t performance_rate_window_ns = 1000000000ULL;
constexpr uint64_t performance_log_interval_ns = 3000000000ULL;

struct RateCounter {
    uint64_t window_start_ns = 0;
    uint32_t count = 0;
    double per_second = 0.0;
};

struct DiagnosticMetric {
    double average = 0.0;
    double maximum = 0.0;
    double last = 0.0;
    uint32_t count = 0;
};

struct PerformanceStats {
    RateCounter captured_frames;
    RateCounter submitted_frames;
    RateCounter onnx_capture_skipped_frames;
    double capture_ms_avg = 0.0;
    double convert_ms_avg = 0.0;
    DiagnosticMetric detection_result_latency_ms;
    DiagnosticMetric target_crop_delta_px;
    DiagnosticMetric current_crop_delta_px;
    uint64_t captured_total = 0;
    uint64_t submitted_total = 0;
    uint64_t capture_skipped_total = 0;
    uint32_t large_target_jump_count = 0;
    double last_target_jump_px = 0.0;
    double last_limited_target_delta_px = 0.0;
    uint64_t last_target_jump_ns = 0;
    int source_format = -1;
    uint32_t source_width = 0;
    uint32_t source_height = 0;
    uint64_t last_log_ns = 0;
};

struct PerformanceSnapshot {
    double capture_fps = 0.0;
    double submit_fps = 0.0;
    double onnx_capture_skip_fps = 0.0;
    double capture_ms_avg = 0.0;
    double convert_ms_avg = 0.0;
    double detection_result_latency_avg_ms = 0.0;
    double detection_result_latency_max_ms = 0.0;
    double detection_result_latency_last_ms = 0.0;
    uint64_t captured_total = 0;
    uint64_t submitted_total = 0;
    uint64_t capture_skipped_total = 0;
    double target_crop_delta_avg_px = 0.0;
    double target_crop_delta_max_px = 0.0;
    double current_crop_delta_avg_px = 0.0;
    double current_crop_delta_max_px = 0.0;
    uint32_t large_target_jump_count = 0;
    double last_target_jump_px = 0.0;
    double last_limited_target_delta_px = 0.0;
    bool recent_target_jump = false;
    int source_format = -1;
    uint32_t source_width = 0;
    uint32_t source_height = 0;
};

struct AutoFramingFilter {
    obs_source_t* source = nullptr;
    AutoFramingSettings settings = default_settings();
    std::mutex settings_mutex;

    std::mutex tracking_mutex;
    IouTracker iou_tracker;
    ByteTrackTracker bytetrack_tracker;
    CropController crop_controller;
    FramingControl framing_control;
    FramingState last_framing_properties_state = FramingState::Tracking; // video_tick only
    FrameSizeGuard frame_size_guard;                                     // video_tick only
    std::atomic<FrameSizeMismatch> frame_size_guard_mismatch{
        FrameSizeMismatch::None}; // Published for the properties callbacks.
    obs_hotkey_pair_id pause_hotkeys = OBS_INVALID_HOTKEY_PAIR_ID;
    obs_hotkey_pair_id wide_hotkeys = OBS_INVALID_HOTKEY_PAIR_ID;
    uint64_t crop_update_sequence = 0; // tracking_mutex only; never reset
    // Only accessed under tracking_mutex and retained across resets.
    uint64_t tracker_call_sequence = 0;
    uint64_t tracker_reset_count = 0;
    uint64_t lock_external_change_count = 0;
    RuntimeObservationTrackerCall last_observed_tracker_call;
    PresenterMotionEstimator presenter_motion_estimator;
    PresenterBodyEstimator presenter_body_estimator;
    CropRenderer renderer;

    std::atomic<uint64_t> last_submit_ns{0};
    uint64_t last_detection_log_ns = 0;
    uint64_t last_detection_age_log_ns = 0;
    uint64_t last_processed_detection_timestamp_ns = 0;
    TickWaitingStatus tick_waiting_status; // video_tick only
    uint64_t last_crop_log_ns = 0;
    bool debug_data_published = false; // Only video_tick uses this publication state.
    std::vector<PersonTrack> tracks;
    std::vector<PersonTrack> debug_tracks;
    SubjectLockState subject_lock;
    std::atomic<bool> detector_available{false};
    std::atomic<bool> pose_model_available{false};
    std::atomic<bool> detector_worker_busy{false};
    std::atomic<WorkerFault> worker_fault{WorkerFault::None};
    std::atomic<CallbackFaultCode> callback_fault{no_callback_fault};
    std::atomic<FilterFaultAuthority> fault_authority{FilterFaultAuthority::None};
    std::atomic<bool> filter_fault_logged{false};
    std::atomic<bool> fault_status_pending{false};
    std::unique_ptr<RuntimeObservation> runtime_observation;

    std::mutex latest_frame_mutex;
    SourceFrameSnapshot latest_frame;
    bool has_latest_frame = false;
    uint64_t latest_frame_capture_ns = 0;
    uint64_t latest_source_frame_ns = 0;

    WorkerThreadPool::Handle detection_thread;
    std::mutex worker_mutex;
    std::condition_variable worker_cv;
    WorkerCancellationCoordinator worker_cancellation;
    bool pending_frame_available = false;
    uint64_t pending_generation = 0;
    bool worker_enabled = true;
    bool render_enabled = true;
    SourceFrameSnapshot pending_frame;
    AutoFramingSettings pending_settings;
    WorkerSessionCoordinator session_coordinator;
    WorkerPublicationGate publication_gate;
    SettingsTransitionCoordinator settings_transition;
    // Lock-order policy: pose timing is always snapshotted independently. Never hold this state while
    // taking detector/tracking/runtime locks, loading models, copying ROIs, or running inference.
    PoseTimingState pose_timing;
    Rect pose_target_box;
    int pose_target_track_id = -1;
    PoseAnchorStabilizer pose_stabilizer;
    uint32_t pose_source_width = 0;
    uint32_t pose_source_height = 0;

    std::mutex detection_result_mutex;
    std::vector<Detection> latest_detections;
    uint32_t latest_detection_frame_width = 0;
    uint32_t latest_detection_frame_height = 0;
    uint64_t latest_detection_timestamp_ns = 0;
    uint64_t latest_detection_generation = 0;
    bool latest_detection_available = false;

    std::mutex debug_mutex;
    DebugOverlayData debug_data;

    std::mutex runtime_mutex;
    RuntimeInfo runtime;
    std::string last_applied_user_preset = public_default_user_preset_id;

    std::mutex performance_mutex;
    PerformanceStats performance;

    std::mutex reacquisition_mutex;
    ReacquisitionRuntime reacquisition;
    double smoothed_inference_ms = 0.0;

    std::atomic<bool> unsupported_frame_logged{false};
    std::atomic<bool> captured_frame_logged{false};

    std::atomic<float> crop_x{0.0f};
    std::atomic<float> crop_y{0.0f};
    std::atomic<float> crop_width{0.0f};
    std::atomic<float> crop_height{0.0f};
    std::atomic<uint32_t> source_width{0};
    std::atomic<uint32_t> source_height{0};
};

WorkerFault current_worker_fault(const AutoFramingFilter* filter) noexcept {
    return filter != nullptr ? filter->worker_fault.load(std::memory_order_acquire) : WorkerFault::None;
}

CallbackFaultCode current_callback_fault(const AutoFramingFilter* filter) noexcept {
    return filter != nullptr ? filter->callback_fault.load(std::memory_order_acquire) : no_callback_fault;
}

bool current_filter_faulted(const AutoFramingFilter* filter) noexcept {
    return filter != nullptr && filter_faulted(current_worker_fault(filter), current_callback_fault(filter));
}

bool current_worker_stopping(const AutoFramingFilter* filter) noexcept {
    return filter != nullptr && filter->worker_cancellation.stop_requested();
}

template <typename Publisher> void publish_ordinary_runtime_status(AutoFramingFilter* filter, Publisher&& publisher) {
    if (filter == nullptr) {
        return;
    }

    publish_ordinary_status(
        filter->runtime_mutex, filter->fault_status_pending,
        [filter]() noexcept { return current_filter_faulted(filter); }, std::forward<Publisher>(publisher));
}

void set_runtime_status(AutoFramingFilter* filter, RuntimeStatus status, std::string detail) {
    publish_ordinary_runtime_status(filter, [&] {
        filter->runtime.status = status;
        filter->runtime.status_detail = std::move(detail);
    });
}

void apply_filter_fail_stop(AutoFramingFilter* filter) noexcept {
    filter->detector_worker_busy.store(false, std::memory_order_release);
    filter->detector_available.store(false, std::memory_order_release);
    filter->pose_model_available.store(false, std::memory_order_release);
    filter->publication_gate.invalidate_without_wait();
}

void latch_worker_fault(AutoFramingFilter* filter, WorkerFault fault) noexcept {
    if (filter == nullptr || !worker_faulted(fault)) {
        return;
    }

    if (!latch_first_worker_fault(filter->worker_fault, fault)) {
        return;
    }
    apply_filter_fail_stop(filter);
    latch_first_filter_fault(filter->fault_authority, FilterFaultAuthority::Worker);
    request_fault_status_publication(filter->fault_status_pending);
}

void latch_callback_fault(AutoFramingFilter* filter, CallbackBoundary boundary,
                          CallbackExceptionClass exception) noexcept {
    if (filter == nullptr || !latch_first_callback_fault(filter->callback_fault, boundary, exception)) {
        return;
    }

    apply_filter_fail_stop(filter);
    latch_first_filter_fault(filter->fault_authority, FilterFaultAuthority::Callback);
    request_fault_status_publication(filter->fault_status_pending);
}

const char* callback_boundary_name(CallbackBoundary boundary) noexcept {
    switch (boundary) {
    case CallbackBoundary::Update:
        return "update";
    case CallbackBoundary::VideoTick:
        return "video tick";
    case CallbackBoundary::FilterVideo:
        return "filter video";
    case CallbackBoundary::VideoRender:
        return "video render";
    case CallbackBoundary::LockCurrentSubject:
        return "lock current subject";
    case CallbackBoundary::UnlockSubject:
        return "unlock subject";
    case CallbackBoundary::None:
    default:
        return "unknown callback";
    }
}

const char* callback_exception_name(CallbackExceptionClass exception) noexcept {
    switch (exception) {
    case CallbackExceptionClass::BadAllocation:
        return "allocation failure";
    case CallbackExceptionClass::StandardException:
        return "standard exception";
    case CallbackExceptionClass::UnknownException:
        return "unknown exception";
    case CallbackExceptionClass::None:
    default:
        return "unknown failure";
    }
}

void reassert_filter_fault_status(AutoFramingFilter* filter) noexcept {
    if (filter == nullptr || !current_filter_faulted(filter)) {
        return;
    }

    const FilterFaultAuthority authority = filter->fault_authority.load(std::memory_order_acquire);
    if (authority == FilterFaultAuthority::None) {
        return;
    }

    try {
        publish_fault_status_if_requested(
            filter->runtime_mutex, filter->fault_status_pending,
            [filter]() noexcept { return current_filter_faulted(filter); },
            [&] {
                filter->runtime.status = RuntimeStatus::Error;
                filter->runtime.faulted = true;
                filter->runtime.status_detail = authority == FilterFaultAuthority::Callback
                                                    ? "An OBS callback failed; recreate the filter to resume auto "
                                                      "framing. Video is passing through."
                                                    : "Detection worker stopped; the filter is passing through video.";
            });
    } catch (...) {
        // The request stays armed for a later bounded retry; atomic fail-stop remains effective.
    }
}

void log_filter_fault_once(AutoFramingFilter* filter) noexcept {
    if (filter == nullptr || !current_filter_faulted(filter)) {
        return;
    }

    const FilterFaultAuthority authority = filter->fault_authority.load(std::memory_order_acquire);
    if (authority == FilterFaultAuthority::None) {
        return;
    }

    if (!filter->filter_fault_logged.exchange(true, std::memory_order_acq_rel)) {
        try {
            if (authority == FilterFaultAuthority::Callback) {
                const CallbackFaultCode fault = current_callback_fault(filter);
                blog(LOG_ERROR,
                     "[obs-auto-framing] %s callback stopped after %s; recreate the filter to resume auto framing. "
                     "Video is passing through.",
                     callback_boundary_name(callback_fault_boundary(fault)),
                     callback_exception_name(callback_fault_exception(fault)));
            } else {
                const WorkerFault fault = current_worker_fault(filter);
                const char* fault_kind =
                    fault == WorkerFault::ThreadStartFailure
                        ? "thread startup"
                        : (fault == WorkerFault::StandardException ? "standard exception" : "unknown exception");
                blog(LOG_ERROR,
                     "[obs-auto-framing] detection worker stopped after %s; detector is disabled and the filter is "
                     "passing through video.",
                     fault_kind);
            }
        } catch (...) {
            // The atomic fail-stop state remains effective if diagnostic publication cannot allocate.
        }
    }
    if (fault_status_publication_requested(filter->fault_status_pending, current_filter_faulted(filter))) {
        reassert_filter_fault_status(filter);
    }
}

void set_runtime_detector_state(AutoFramingFilter* filter, DetectorBackend backend, ModelFamily model_family,
                                DetectorModelQuality model_quality, std::string model_path, bool model_loaded,
                                RuntimeStatus status, std::string detail, std::string detector_gpu,
                                DirectMlFallbackReason fallback_reason, std::string gpu_name = {}) {
    if (filter == nullptr) {
        return;
    }

    publish_ordinary_runtime_status(filter, [&] {
        filter->runtime.detector_backend = backend;
        filter->runtime.detector_gpu = std::move(detector_gpu);
        filter->runtime.detector_gpu_name = std::move(gpu_name);
        filter->runtime.detector_fallback_reason = fallback_reason;
        filter->runtime.model_family = model_family;
        filter->runtime.detector_model_quality = model_quality;
        filter->runtime.model_path = std::move(model_path);
        filter->runtime.model_loaded = model_loaded;
        filter->runtime.status = status;
        filter->runtime.status_detail = std::move(detail);
    });
}

void set_runtime_subject_lock_state(AutoFramingFilter* filter, SubjectLockMode mode, std::vector<int> locked_track_ids,
                                    bool locked_subject_lost, size_t ignored_detection_count) {
    if (filter == nullptr) {
        return;
    }

    std::lock_guard<std::mutex> lock(filter->runtime_mutex);
    filter->runtime.subject_lock_mode = mode;
    filter->runtime.locked_track_ids = std::move(locked_track_ids);
    filter->runtime.subject_lock_lost = locked_subject_lost;
    filter->runtime.ignored_detection_count = ignored_detection_count;
}

void set_runtime_inference_stats(AutoFramingFilter* filter, double inference_ms, size_t detection_count) {
    if (filter == nullptr) {
        return;
    }

    double smoothed = inference_ms;
    {
        std::lock_guard<std::mutex> adaptive_lock(filter->reacquisition_mutex);
        filter->smoothed_inference_ms = filter->smoothed_inference_ms <= 0.0
                                            ? inference_ms
                                            : filter->smoothed_inference_ms * 0.80 + inference_ms * 0.20;
        smoothed = filter->smoothed_inference_ms;
    }
    std::lock_guard<std::mutex> lock(filter->runtime_mutex);
    filter->runtime.last_inference_ms = inference_ms;
    filter->runtime.last_detection_count = detection_count;
    filter->runtime.smoothed_inference_ms = smoothed;
}

void set_runtime_reacquisition_stats(AutoFramingFilter* filter, const ReacquisitionConfig& config,
                                     const ReacquisitionRuntime& adaptive, uint32_t effective_interval_ms,
                                     bool inference_budget_limited, float candidate_floor, uint64_t now_ns,
                                     bool consumed_result) {
    if (filter == nullptr)
        return;
    std::lock_guard<std::mutex> lock(filter->runtime_mutex);
    filter->runtime.effective_detection_interval_ms = effective_interval_ms;
    filter->runtime.burst_target_interval_ms = config.burst_interval_ms;
    filter->runtime.inference_budget_limited = inference_budget_limited;
    filter->runtime.reacquisition_state = adaptive.state;
    filter->runtime.reacquisition_reason = adaptive.reason;
    filter->runtime.last_high_confidence_confirmation_ns = adaptive.last_high_confidence_ns;
    filter->runtime.time_since_high_confidence_confirmation_ms =
        adaptive.last_high_confidence_ns == 0 || now_ns < adaptive.last_high_confidence_ns
            ? 0
            : static_cast<uint32_t>(std::min<uint64_t>((now_ns - adaptive.last_high_confidence_ns) / 1000000ULL,
                                                       std::numeric_limits<uint32_t>::max()));
    filter->runtime.reacquisition_last_duration_ms = adaptive.last_duration_ms;
    filter->runtime.reacquisition_success_count = adaptive.successful_reacquisitions;
    filter->runtime.reacquisition_failure_count = adaptive.failed_reacquisitions;
    filter->runtime.detector_candidate_floor = candidate_floor;
    if (consumed_result) {
        ++filter->runtime.results_total;
        filter->runtime.last_consumed_ns = now_ns;
        if (adaptive.last_high_confidence_ns == now_ns)
            ++filter->runtime.confirmed_results_total;
    }
}

std::string source_format_label(int source_format) {
    if (source_format < 0) {
        return "n/a";
    }

    const char* name = get_video_format_name(static_cast<video_format>(source_format));
    char buffer[96] = {};
    std::snprintf(buffer, sizeof(buffer), "%d (%s)", source_format, name != nullptr ? name : "unknown");
    return buffer;
}

void refresh_rate_counter(RateCounter& counter, uint64_t now_ns) {
    if (counter.window_start_ns == 0) {
        counter.window_start_ns = now_ns;
        return;
    }

    if (now_ns < counter.window_start_ns) {
        counter.window_start_ns = now_ns;
        counter.count = 0;
        counter.per_second = 0.0;
        return;
    }

    const uint64_t elapsed_ns = now_ns - counter.window_start_ns;
    if (elapsed_ns >= performance_rate_window_ns) {
        counter.per_second = static_cast<double>(counter.count) * 1000000000.0 / static_cast<double>(elapsed_ns);
        counter.count = 0;
        counter.window_start_ns = now_ns;
    }
}

void record_rate_counter(RateCounter& counter, uint64_t now_ns) {
    if (counter.window_start_ns == 0) {
        counter.window_start_ns = now_ns;
    }
    ++counter.count;
    refresh_rate_counter(counter, now_ns);
}

void record_diagnostic_metric(DiagnosticMetric& metric, double value) {
    if (!std::isfinite(value) || value < 0.0) {
        return;
    }

    metric.average = metric.count == 0 ? value : metric.average * 0.85 + value * 0.15;
    metric.maximum = std::max(metric.maximum * 0.98, value);
    metric.last = value;
    ++metric.count;
}

PerformanceSnapshot performance_snapshot_locked(PerformanceStats& performance, uint64_t now_ns) {
    refresh_rate_counter(performance.captured_frames, now_ns);
    refresh_rate_counter(performance.submitted_frames, now_ns);
    refresh_rate_counter(performance.onnx_capture_skipped_frames, now_ns);

    PerformanceSnapshot snapshot;
    snapshot.capture_fps = performance.captured_frames.per_second;
    snapshot.submit_fps = performance.submitted_frames.per_second;
    snapshot.onnx_capture_skip_fps = performance.onnx_capture_skipped_frames.per_second;
    snapshot.capture_ms_avg = performance.capture_ms_avg;
    snapshot.convert_ms_avg = performance.convert_ms_avg;
    snapshot.detection_result_latency_avg_ms = performance.detection_result_latency_ms.average;
    snapshot.detection_result_latency_max_ms = performance.detection_result_latency_ms.maximum;
    snapshot.detection_result_latency_last_ms = performance.detection_result_latency_ms.last;
    snapshot.captured_total = performance.captured_total;
    snapshot.submitted_total = performance.submitted_total;
    snapshot.capture_skipped_total = performance.capture_skipped_total;
    snapshot.target_crop_delta_avg_px = performance.target_crop_delta_px.average;
    snapshot.target_crop_delta_max_px = performance.target_crop_delta_px.maximum;
    snapshot.current_crop_delta_avg_px = performance.current_crop_delta_px.average;
    snapshot.current_crop_delta_max_px = performance.current_crop_delta_px.maximum;
    snapshot.large_target_jump_count = performance.large_target_jump_count;
    snapshot.last_target_jump_px = performance.last_target_jump_px;
    snapshot.last_limited_target_delta_px = performance.last_limited_target_delta_px;
    snapshot.recent_target_jump = performance.last_target_jump_ns != 0 && now_ns >= performance.last_target_jump_ns &&
                                  now_ns - performance.last_target_jump_ns <= performance_log_interval_ns;
    snapshot.source_format = performance.source_format;
    snapshot.source_width = performance.source_width;
    snapshot.source_height = performance.source_height;
    return snapshot;
}

void set_runtime_performance_stats(AutoFramingFilter* filter, const PerformanceSnapshot& snapshot) {
    if (filter == nullptr) {
        return;
    }

    std::lock_guard<std::mutex> lock(filter->runtime_mutex);
    filter->runtime.capture_fps = snapshot.capture_fps;
    filter->runtime.detection_submit_fps = snapshot.submit_fps;
    filter->runtime.onnx_capture_skip_fps = snapshot.onnx_capture_skip_fps;
    filter->runtime.capture_ms_avg = snapshot.capture_ms_avg;
    filter->runtime.detection_result_latency_avg_ms = snapshot.detection_result_latency_avg_ms;
    filter->runtime.detection_result_latency_max_ms = snapshot.detection_result_latency_max_ms;
    filter->runtime.capture_source_format = source_format_label(snapshot.source_format);
    filter->runtime.capture_source_width = snapshot.source_width;
    filter->runtime.capture_source_height = snapshot.source_height;
}

void record_capture_performance(AutoFramingFilter* filter, uint64_t now_ns, double capture_ms, video_format format,
                                uint32_t width, uint32_t height) {
    if (filter == nullptr) {
        return;
    }

    PerformanceSnapshot snapshot;
    {
        std::lock_guard<std::mutex> lock(filter->performance_mutex);
        record_rate_counter(filter->performance.captured_frames, now_ns);
        ++filter->performance.captured_total;
        filter->performance.capture_ms_avg = filter->performance.capture_ms_avg <= 0.0
                                                 ? capture_ms
                                                 : filter->performance.capture_ms_avg * 0.8 + capture_ms * 0.2;
        filter->performance.source_format = static_cast<int>(format);
        filter->performance.source_width = width;
        filter->performance.source_height = height;
        snapshot = performance_snapshot_locked(filter->performance, now_ns);
    }
    set_runtime_performance_stats(filter, snapshot);
}

void record_onnx_capture_skip(AutoFramingFilter* filter, uint64_t now_ns, video_format format, uint32_t width,
                              uint32_t height) {
    if (filter == nullptr) {
        return;
    }

    PerformanceSnapshot snapshot;
    {
        std::lock_guard<std::mutex> lock(filter->performance_mutex);
        record_rate_counter(filter->performance.onnx_capture_skipped_frames, now_ns);
        ++filter->performance.capture_skipped_total;
        filter->performance.source_format = static_cast<int>(format);
        filter->performance.source_width = width;
        filter->performance.source_height = height;
        snapshot = performance_snapshot_locked(filter->performance, now_ns);
    }
    set_runtime_performance_stats(filter, snapshot);
}

void record_submitted_detection_frame(AutoFramingFilter* filter, uint64_t now_ns) {
    if (filter == nullptr) {
        return;
    }

    PerformanceSnapshot snapshot;
    {
        std::lock_guard<std::mutex> lock(filter->performance_mutex);
        record_rate_counter(filter->performance.submitted_frames, now_ns);
        ++filter->performance.submitted_total;
        snapshot = performance_snapshot_locked(filter->performance, now_ns);
    }
    set_runtime_performance_stats(filter, snapshot);
}

double large_target_jump_threshold_px(uint32_t width, uint32_t height) {
    const double diagonal = std::sqrt(static_cast<double>(width) * static_cast<double>(width) +
                                      static_cast<double>(height) * static_cast<double>(height));
    return std::max(32.0, diagonal * 0.025);
}

void record_detection_result_latency(AutoFramingFilter* filter, uint64_t consumed_now_ns,
                                     uint64_t captured_monotonic_ns) {
    double latency_ms = 0.0;
    if (filter == nullptr || !detection_result_latency_ms(consumed_now_ns, captured_monotonic_ns, latency_ms)) {
        return;
    }

    PerformanceSnapshot snapshot;
    {
        std::lock_guard<std::mutex> lock(filter->performance_mutex);
        record_diagnostic_metric(filter->performance.detection_result_latency_ms, latency_ms);
        snapshot = performance_snapshot_locked(filter->performance, consumed_now_ns);
    }
    set_runtime_performance_stats(filter, snapshot);
}

void record_crop_motion_performance(AutoFramingFilter* filter, uint64_t now_ns,
                                    const CropMotionDiagnostics& diagnostics, bool has_detection_update, uint32_t width,
                                    uint32_t height) {
    if (filter == nullptr) {
        return;
    }

    const double jump_threshold_px = large_target_jump_threshold_px(width, height);
    {
        std::lock_guard<std::mutex> lock(filter->performance_mutex);
        record_diagnostic_metric(filter->performance.target_crop_delta_px, diagnostics.target_delta_px);
        record_diagnostic_metric(filter->performance.current_crop_delta_px, diagnostics.current_delta_px);
        if (has_detection_update && diagnostics.raw_target_delta_px > jump_threshold_px) {
            ++filter->performance.large_target_jump_count;
            filter->performance.last_target_jump_px = diagnostics.raw_target_delta_px;
            filter->performance.last_limited_target_delta_px =
                diagnostics.target_jump_limited ? diagnostics.target_delta_px : diagnostics.raw_target_delta_px;
            filter->performance.last_target_jump_ns = now_ns;
        }
    }
}

void maybe_log_pipeline_performance(AutoFramingFilter* filter, const AutoFramingSettings& settings, uint64_t now_ns) {
    if (filter == nullptr) {
        return;
    }

    PerformanceSnapshot snapshot;
    {
        std::lock_guard<std::mutex> lock(filter->performance_mutex);
        if (filter->performance.last_log_ns == 0) {
            filter->performance.last_log_ns = now_ns;
            return;
        }
        if (now_ns >= filter->performance.last_log_ns &&
            now_ns - filter->performance.last_log_ns < performance_log_interval_ns) {
            return;
        }
        filter->performance.last_log_ns = now_ns;
        snapshot = performance_snapshot_locked(filter->performance, now_ns);
    }
    set_runtime_performance_stats(filter, snapshot);

    double inference_ms = 0.0;
    size_t last_detection_count = 0;
    size_t active_track_count = 0;
    size_t lost_track_count = 0;
    float active_track_confidence = 0.0f;
    TrackerDiagnostics tracker_diagnostics;
    {
        std::lock_guard<std::mutex> lock(filter->runtime_mutex);
        inference_ms = filter->runtime.last_inference_ms;
        last_detection_count = filter->runtime.last_detection_count;
        active_track_count = filter->runtime.active_track_count;
        lost_track_count = filter->runtime.lost_track_count;
        active_track_confidence = filter->runtime.active_track_confidence;
        tracker_diagnostics = filter->runtime.tracker_diagnostics;
    }

    const std::string format = source_format_label(snapshot.source_format);
    blog(LOG_INFO,
         "[obs-auto-framing] performance capture_ms_avg=%.2f capture_fps=%.1f submit_fps=%.1f "
         "onnx_capture_skip_fps=%.1f inference_ms=%.2f detection_latency_avg_ms=%.1f "
         "detection_latency_max_ms=%.1f target_delta_avg_px=%.1f target_delta_max_px=%.1f "
         "current_delta_avg_px=%.1f current_delta_max_px=%.1f target_jump_recent=%d "
         "target_jump_count=%u target_jump_raw_px=%.1f target_jump_limited_px=%.1f detections=%zu "
         "active=%zu lost=%zu active_confidence=%.2f low_conf_matches=%zu occlusion_hold=%d "
         "occlusion_hold_age_ms=%u locked_reacquired=%d backend=%s model=%s source_format=%s "
         "source_resolution=%ux%u worker_convert_ms_avg=%.2f",
         snapshot.capture_ms_avg, snapshot.capture_fps, snapshot.submit_fps, snapshot.onnx_capture_skip_fps,
         inference_ms, snapshot.detection_result_latency_avg_ms, snapshot.detection_result_latency_max_ms,
         snapshot.target_crop_delta_avg_px, snapshot.target_crop_delta_max_px, snapshot.current_crop_delta_avg_px,
         snapshot.current_crop_delta_max_px, snapshot.recent_target_jump ? 1 : 0, snapshot.large_target_jump_count,
         snapshot.last_target_jump_px, snapshot.last_limited_target_delta_px, last_detection_count, active_track_count,
         lost_track_count, active_track_confidence, tracker_diagnostics.low_confidence_matched_updates,
         tracker_diagnostics.occlusion_hold_active ? 1 : 0, tracker_diagnostics.occlusion_hold_age_ms,
         tracker_diagnostics.locked_subject_reacquired ? 1 : 0, detector_backend_to_string(settings.detector_backend),
         detector_model_quality_to_string(settings.detector_model_quality), format.c_str(), snapshot.source_width,
         snapshot.source_height, snapshot.convert_ms_avg);
}

void set_runtime_detection_age(AutoFramingFilter* filter, uint64_t last_detection_timestamp_ns, double detection_age_ms,
                               uint32_t detection_interval_ms, TrackerRuntimeState tracker_runtime_state) {
    if (filter == nullptr) {
        return;
    }

    std::lock_guard<std::mutex> lock(filter->runtime_mutex);
    filter->runtime.last_detection_timestamp_ns = last_detection_timestamp_ns;
    filter->runtime.detection_age_ms = detection_age_ms;
    filter->runtime.detection_interval_ms = detection_interval_ms;
    filter->runtime.tracker_runtime_state = tracker_runtime_state;
}

void set_runtime_tracking_stats(AutoFramingFilter* filter, TrackingAlgorithm algorithm, size_t active_track_count,
                                size_t lost_track_count, float active_track_confidence,
                                const TrackerDiagnostics& diagnostics, const Rect& current_crop, uint32_t width,
                                uint32_t height, FramingState operator_state) {
    if (filter == nullptr) {
        return;
    }

    std::lock_guard<std::mutex> lock(filter->runtime_mutex);
    filter->runtime.tracking_algorithm = algorithm;
    filter->runtime.active_track_count = active_track_count;
    filter->runtime.lost_track_count = lost_track_count;
    filter->runtime.active_track_confidence = active_track_confidence;
    filter->runtime.tracker_diagnostics = diagnostics;
    filter->runtime.current_crop = current_crop;
    filter->runtime.operator_state = visible_framing_state(operator_state);
    filter->runtime.source_width = width;
    filter->runtime.source_height = height;
}

RuntimeInfo runtime_info_for(void* data) {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    if (filter == nullptr) {
        return {};
    }

    std::lock_guard<std::mutex> lock(filter->runtime_mutex);
    return filter->runtime;
}

bool env_flag_enabled(const char* name) {
    const char* value = std::getenv(name);
    if (value == nullptr || value[0] == '\0') {
        return false;
    }

    return std::strcmp(value, "0") != 0 && std::strcmp(value, "false") != 0 && std::strcmp(value, "FALSE") != 0;
}

const char* text(const char* key) {
    const char* translated = obs_module_text(key);
    return translated != nullptr ? translated : key;
}

const char* runtime_status_to_string(RuntimeStatus status) {
    switch (status) {
    case RuntimeStatus::Disabled:
        return "Disabled";
    case RuntimeStatus::Running:
        return "Running";
    case RuntimeStatus::Starting:
        return directml_starting_status();
    case RuntimeStatus::DetectorUnavailable:
        return "Detector unavailable";
    case RuntimeStatus::ModelMissing:
        return "Model missing";
    case RuntimeStatus::Error:
    case RuntimeStatus::Fault:
        return "Error";
    case RuntimeStatus::NoFrameYet:
    default:
        return "No frame yet";
    }
}

const char* tracking_algorithm_display(TrackingAlgorithm algorithm) {
    return algorithm == TrackingAlgorithm::SimpleIou ? "Simple IoU" : "ByteTrack";
}

const char* tracking_algorithm_short_display(TrackingAlgorithm algorithm) {
    return algorithm == TrackingAlgorithm::SimpleIou ? "IOU" : "BT";
}

const char* tracker_runtime_state_display(TrackerRuntimeState state) {
    switch (state) {
    case TrackerRuntimeState::Detecting:
        return "using latest detector result";
    case TrackerRuntimeState::PredictionGuarded:
        return "prediction drift guard active";
    case TrackerRuntimeState::Predicting:
    default:
        return "predicting between detector results";
    }
}

struct CallbackObservationSnapshotContext {
    AutoFramingFilter* filter = nullptr;
    uint64_t now_ns = 0;
    bool text_valid = true;
};

void copy_runtime_observation_text(CallbackObservationSnapshotContext& context, RuntimeObservationText& destination,
                                   std::string_view value) noexcept {
    context.text_valid = set_runtime_observation_text(destination, value) && context.text_valid;
}

void copy_runtime_observation_runtime(void* raw_context, RuntimeObservationSample& sample) noexcept {
    auto* context = static_cast<CallbackObservationSnapshotContext*>(raw_context);
    const RuntimeInfo& runtime = context->filter->runtime;
    sample.detector_interval_effective_ms = runtime.effective_detection_interval_ms;
    sample.detector_inference_last_ms = runtime.last_inference_ms;
    sample.detector_inference_smoothed_ms = runtime.smoothed_inference_ms;
    sample.detection_age_ms = runtime.detection_age_ms;
    sample.detection_count = runtime.last_detection_count;
    copy_runtime_observation_text(*context, sample.tracker_state,
                                  tracker_runtime_state_display(runtime.tracker_runtime_state));
    sample.lost_track_count = runtime.lost_track_count;
    copy_runtime_observation_text(*context, sample.subject_lock_mode,
                                  subject_lock_mode_to_string(runtime.subject_lock_mode));
    for (const int track_id : runtime.locked_track_ids)
        add_runtime_observation_id(sample.locked_track_ids, track_id);
    sample.subject_lock_lost = runtime.subject_lock_lost;
    sample.ignored_detection_count = runtime.ignored_detection_count;
    copy_runtime_observation_text(*context, sample.reacquisition_state,
                                  reacquisition_state_to_string(runtime.reacquisition_state));
    copy_runtime_observation_text(*context, sample.reacquisition_reason, runtime.reacquisition_reason);
    sample.reacquisition_burst_interval_ms = runtime.burst_target_interval_ms;
    sample.inference_budget_limited = runtime.inference_budget_limited;
    sample.reacquisition_last_duration_ms = runtime.reacquisition_last_duration_ms;
    sample.reacquisition_success_total = runtime.reacquisition_success_count;
    sample.reacquisition_failure_total = runtime.reacquisition_failure_count;
    sample.low_confidence_candidate_count = runtime.tracker_diagnostics.low_confidence_candidates;
    sample.low_confidence_match_count = runtime.tracker_diagnostics.low_confidence_matched_updates;
    sample.occlusion_hold_active = runtime.tracker_diagnostics.occlusion_hold_active;
    sample.occlusion_hold_age_ms = runtime.tracker_diagnostics.occlusion_hold_age_ms;
    sample.recently_lost_recovery_active = runtime.tracker_diagnostics.recently_lost_track_recovery_active;
    sample.locked_subject_reacquired = runtime.tracker_diagnostics.locked_subject_reacquired;
    copy_runtime_observation_text(*context, sample.pose_state, runtime.pose_state);
    copy_runtime_observation_text(*context, sample.pose_reason, runtime.pose_reason);
    sample.pose_track_id = runtime.pose_associated_track_id;
    sample.pose_interval_configured_ms = runtime.pose_configured_interval_ms;
    sample.pose_interval_effective_ms = runtime.pose_effective_interval_ms;
    sample.pose_inference_last_ms = runtime.last_pose_inference_ms;
    sample.pose_inference_smoothed_ms = runtime.smoothed_pose_inference_ms;
    sample.pose_result_age_ms = runtime.pose_result_age_ms;
    sample.pose_acquisition_count = runtime.pose_acquisition_count;
    sample.pose_hold_age_ms = runtime.pose_hold_age_ms;
    copy_runtime_observation_text(*context, sample.pose_anchor_method, runtime.pose_anchor_method);
}

void copy_runtime_observation_performance(void* raw_context, RuntimeObservationSample& sample) noexcept {
    const auto* context = static_cast<const CallbackObservationSnapshotContext*>(raw_context);
    const PerformanceSnapshot performance = performance_snapshot_locked(context->filter->performance, context->now_ns);
    sample.capture_fps = performance.capture_fps;
    sample.detector_submit_fps = performance.submit_fps;
    sample.capture_skip_fps = performance.onnx_capture_skip_fps;
    sample.capture_total = performance.captured_total;
    sample.detector_submit_total = performance.submitted_total;
    sample.capture_skip_total = performance.capture_skipped_total;
    sample.capture_ms_avg = performance.capture_ms_avg;
    sample.detection_result_latency_last_ms = performance.detection_result_latency_last_ms;
    sample.detection_result_latency_avg_ms = performance.detection_result_latency_avg_ms;
}

void copy_runtime_observation_worker(void* raw_context, RuntimeObservationSample& sample) noexcept {
    const auto* context = static_cast<const CallbackObservationSnapshotContext*>(raw_context);
    sample.detector_frame_pending = context->filter->pending_frame_available;
}

void copy_runtime_observation_latest_frame(void* raw_context, RuntimeObservationSample& sample) noexcept {
    const auto* context = static_cast<const CallbackObservationSnapshotContext*>(raw_context);
    sample.captured_frame_available = context->filter->has_latest_frame && context->filter->latest_frame.has_planes();
}

void submit_runtime_observation(AutoFramingFilter* filter, const AutoFramingSettings& settings, uint64_t now_ns,
                                uint32_t width, uint32_t height, bool detection_result_consumed,
                                const std::vector<PersonTrack>& active_tracks,
                                const std::vector<PersonTrack>& debug_tracks, int presenter_track_id,
                                const Rect& presenter_box, const PresenterState& presenter_state,
                                const Rect& current_crop, const Rect& target_crop,
                                const RuntimeObservationCropReplay& crop_replay,
                                const RuntimeObservationIdentity& identity) {
    RuntimeObservation* observation = filter != nullptr ? filter->runtime_observation.get() : nullptr;
    if (observation == nullptr || !observation->active())
        return;

    RuntimeObservationSample sample;
    sample.observation_timestamp_ns = now_ns;
    if (!try_begin_runtime_observation_sample(observation, sample))
        return;
    sample.pipeline_generation = filter->publication_gate.current_generation();
    sample.source_width = width;
    sample.source_height = height;
    sample.detector_interval_configured_ms = settings.detection_interval_ms;
    sample.detection_result_consumed = detection_result_consumed;
    sample.detector_worker_busy = filter->detector_worker_busy.load(std::memory_order_acquire);
    sample.active_track_count = active_tracks.size();
    sample.presenter_track_id = presenter_track_id;
    sample.presenter_box = presenter_box;
    sample.presenter_state = presenter_state;
    sample.crop_replay = crop_replay;
    sample.identity = identity;
    sample.crop_replay.framing_preset = settings.framing_preset;
    sample.crop_replay.min_zoom = settings.min_zoom;
    sample.crop_replay.max_zoom = settings.max_zoom;
    sample.crop_replay.dead_zone = settings.dead_zone;
    sample.crop_replay.tracking_speed = settings.tracking_speed;
    for (const PersonTrack& track : active_tracks)
        add_runtime_observation_id(sample.active_track_ids, track.id);
    for (const PersonTrack& track : debug_tracks) {
        if (track.state == TrackState::Lost)
            add_runtime_observation_id(sample.lost_track_ids, track.id);
    }
    sample.pose_enabled = settings.pose_framing_mode == PoseFramingMode::Auto;
    sample.current_crop = current_crop;
    sample.target_crop = target_crop;

    CallbackObservationSnapshotContext context{filter, now_ns, true};
    const std::array<RuntimeObservationSnapshotSource, 4> sources{{
        {&filter->runtime_mutex, &context, copy_runtime_observation_runtime},
        {&filter->performance_mutex, &context, copy_runtime_observation_performance},
        {&filter->worker_mutex, &context, copy_runtime_observation_worker},
        {&filter->latest_frame_mutex, &context, copy_runtime_observation_latest_frame},
    }};
    if (!try_collect_runtime_observation_snapshots(observation, sample, sources.data(), sources.size()))
        return;
    if (!context.text_valid) {
        observation->record_drop();
        return;
    }
    submit_runtime_observation_sample(observation, sample);
}

float detector_score_floor_for(const AutoFramingSettings& settings) {
    return detector_candidate_floor_for_settings(settings);
}

const char* default_user_preset_id_for_build() {
    return plugin_is_private_dev_lab_build() ? private_lab_default_user_preset_id : public_default_user_preset_id;
}

void apply_user_preset_to_obs_data(obs_data_t* settings, const UserPresetDefinition& preset) {
    if (settings == nullptr) {
        return;
    }

    obs_data_set_bool(settings, setting_keys::auto_framing_enabled, preset.auto_framing_enabled);
    obs_data_set_string(settings, setting_keys::user_preset, preset.id);
    obs_data_set_string(settings, setting_keys::model_family, model_family_to_string(preset.model_family));
    obs_data_set_string(settings, setting_keys::detector_model_quality,
                        detector_model_quality_to_string(preset.detector_model_quality));
    obs_data_set_string(settings, setting_keys::tracking_algorithm,
                        tracking_algorithm_to_string(preset.tracking_algorithm));
    obs_data_set_string(settings, setting_keys::tracking_mode, tracking_mode_to_string(preset.tracking_mode));
    obs_data_set_string(settings, setting_keys::framing_preset, framing_preset_to_string(preset.framing_preset));
    obs_data_set_string(settings, setting_keys::tracking_sensitivity,
                        tracking_sensitivity_to_string(preset.tracking_sensitivity));
    obs_data_set_string(settings, setting_keys::model_path, "");
    obs_data_set_double(settings, setting_keys::tracking_speed, preset.tracking_speed);
    obs_data_set_double(settings, setting_keys::min_zoom, preset.min_zoom);
    obs_data_set_double(settings, setting_keys::max_zoom, preset.max_zoom);
    obs_data_set_int(settings, setting_keys::detection_interval_ms, preset.detection_interval_ms);
    obs_data_set_double(settings, setting_keys::detector_score_floor, preset.detector_score_floor);
    obs_data_set_double(settings, setting_keys::detection_confidence, preset.detection_confidence);
    obs_data_set_string(settings, setting_keys::pose_framing_mode,
                        pose_framing_mode_to_string(preset.pose_framing_mode));
    obs_data_set_string(settings, setting_keys::pose_model_quality,
                        pose_model_quality_to_string(preset.pose_model_quality));
    obs_data_set_string(settings, setting_keys::pose_model_path, "");
    obs_data_set_int(settings, setting_keys::pose_interval_ms, preset.pose_interval_ms);
    obs_data_set_double(settings, setting_keys::bytetrack_track_high_thresh, 0.0);
    obs_data_set_double(settings, setting_keys::bytetrack_track_low_thresh, 0.0);
    obs_data_set_double(settings, setting_keys::bytetrack_new_track_thresh, 0.0);
    obs_data_set_double(settings, setting_keys::bytetrack_match_thresh, 0.0);
    obs_data_set_int(settings, setting_keys::bytetrack_track_buffer_frames, 0);
}

std::string format_subject_lock_status(const RuntimeInfo& runtime) {
    if (runtime.subject_lock_mode == SubjectLockMode::Off) {
        return "Subject lock: off";
    }

    if (runtime.locked_track_ids.empty()) {
        return "Subject lock: waiting for subject";
    }

    std::string status =
        runtime.subject_lock_lost ? "Subject lock: locked subject lost" : "Subject lock: locked to track ID(s)";
    status += " ";
    status += format_track_ids(runtime.locked_track_ids);
    if (runtime.ignored_detection_count > 0) {
        status += " (ignored detections: ";
        status += std::to_string(runtime.ignored_detection_count);
        status += ")";
    }
    return status;
}

std::string format_rect(const Rect& rect) {
    if (!rect.valid()) {
        return "n/a";
    }

    char buffer[128] = {};
    std::snprintf(buffer, sizeof(buffer), "x=%.1f y=%.1f w=%.1f h=%.1f", rect.x, rect.y, rect.width, rect.height);
    return buffer;
}

const char* yolo26_runtime_model_display(DetectorModelQuality quality) {
    switch (quality) {
    case DetectorModelQuality::Yolo26sExperimental:
        return "s (yolo26s.onnx)";
    case DetectorModelQuality::Yolo26mExperimental:
        return "m (yolo26m.onnx)";
    case DetectorModelQuality::CustomYolo:
        return "custom YOLO ONNX";
    default:
        return "n/a";
    }
}

struct RuntimeStatusText {
    std::string auto_framing_enabled;
    std::string plugin_version;
    std::string status;
    std::string processing;
    std::string provider;
    std::string model_family;
    std::string model_quality;
    std::string yolo26_model;
    std::string model_loaded;
    std::string model_path;
    std::string tracker;
    std::string subject_lock;
    std::string inference;
    std::string capture;
    std::string detection_submit;
    std::string detections;
    std::string detection_age;
    std::string tracker_state;
    std::string performance;
    std::string tracks;
    std::string tracker_stability;
    std::string reacquisition;
    std::string intervals;
    std::string confidence_pipeline;
    std::string crop;
    std::string pose;
};

std::string format_performance_guidance(const RuntimeInfo& runtime) {
    const double slow_inference_threshold_ms =
        std::max(200.0, static_cast<double>(runtime.detection_interval_ms) * 1.25);
    if (runtime.detector_model_quality == DetectorModelQuality::AccurateSmall &&
        runtime.last_inference_ms > slow_inference_threshold_ms) {
        char buffer[256] = {};
        std::snprintf(buffer, sizeof(buffer),
                      "Performance: YOLOX-S is more accurate but slower on CPU (last inference %.0f ms). Use "
                      "YOLOX-Tiny or increase Detection Interval.",
                      runtime.last_inference_ms);
        return buffer;
    }

    if (runtime.detector_model_quality == DetectorModelQuality::Yolo26mExperimental &&
        runtime.last_inference_ms > slow_inference_threshold_ms) {
        char buffer[256] = {};
        std::snprintf(buffer, sizeof(buffer),
                      "Performance: YOLO26m may be slow on CPU (last inference %.0f ms). Try DirectML, increase "
                      "Detection Interval, or return to YOLO26s.",
                      runtime.last_inference_ms);
        return buffer;
    }

    if (runtime.capture_ms_avg > 4.0 && runtime.last_inference_ms > 0.0 &&
        runtime.capture_ms_avg > runtime.last_inference_ms) {
        char buffer[256] = {};
        std::snprintf(buffer, sizeof(buffer),
                      "Performance: capture/conversion is currently the larger measured cost (capture %.2f ms, "
                      "inference %.2f ms).",
                      runtime.capture_ms_avg, runtime.last_inference_ms);
        return buffer;
    }

    if (runtime.last_detection_timestamp_ns != 0 &&
        runtime.detection_age_ms > stale_detection_age_threshold_ms(runtime.detection_interval_ms)) {
        return "Performance: detector results are stale; tracker prediction is carrying the crop between detections.";
    }

    return "Performance: OK";
}

std::string_view runtime_status_detail(const RuntimeInfo& runtime) {
    if (runtime.status == RuntimeStatus::Starting)
        return processing_starting_detail(runtime.status_detail == directml_starting_detail(true));
    if (runtime.status == RuntimeStatus::Running && detector_backend_uses_onnx(runtime.detector_backend))
        return processing_running_detail(runtime.detector_backend, runtime.detector_fallback_reason);
    return runtime.status_detail;
}

RuntimeStatusText format_runtime_status_text(const RuntimeInfo& runtime) {
    RuntimeStatusText text;
    text.auto_framing_enabled = std::string("Auto framing enabled: ") + (runtime.auto_framing_enabled ? "yes" : "no");
    text.plugin_version = std::string("Plugin version: ") + plugin_runtime_version_display();
    text.status = std::string("Status: ") + runtime_status_to_string(runtime.status) + " - ";
    text.status += runtime_status_detail(runtime);
    text.processing = processing_line(runtime.detector_backend, runtime.detector_fallback_reason,
                                      directml_available_for_processing, runtime.detector_gpu);
    text.provider = processing_provider_line(runtime.detector_backend, runtime.detector_fallback_reason);
    text.model_family = std::string("Model family: ") + model_family_display(runtime.model_family);
    text.model_quality =
        std::string("Detection model: ") + detector_model_quality_display(runtime.detector_model_quality);
    text.yolo26_model =
        std::string("Selected YOLO26 model: ") + (runtime.model_family == ModelFamily::YoloExperimental
                                                      ? yolo26_runtime_model_display(runtime.detector_model_quality)
                                                      : "n/a");
    text.model_loaded = std::string("Model loaded: ") + (runtime.model_loaded ? "yes" : "no");
    text.model_path = std::string("Model path: ") + (runtime.model_path.empty() ? "n/a" : runtime.model_path);
    char pose_buffer[768] = {};
    std::snprintf(pose_buffer, sizeof(pose_buffer),
                  "Pose-aware framing: %s; state: %s; model: %s; loaded: %s; last/smoothed: %.1f/%.1f ms; "
                  "interval configured/effective: %u/%u ms; instances: %zu; track: %d; anchor: %s; "
                  "acquisition: %u; hold/result age: %u/%.0f ms; reason: %s",
                  pose_framing_mode_to_string(runtime.pose_framing_mode), runtime.pose_state.c_str(),
                  runtime.pose_model_path.empty() ? "n/a" : runtime.pose_model_path.c_str(),
                  runtime.pose_model_loaded ? "yes" : "no", runtime.last_pose_inference_ms,
                  runtime.smoothed_pose_inference_ms, runtime.pose_configured_interval_ms,
                  runtime.pose_effective_interval_ms, runtime.pose_instances, runtime.pose_associated_track_id,
                  runtime.pose_anchor_method.c_str(), runtime.pose_acquisition_count, runtime.pose_hold_age_ms,
                  runtime.pose_result_age_ms, runtime.pose_reason.c_str());
    text.pose = pose_buffer;
    text.tracker = std::string("Tracker: ") + tracking_algorithm_display(runtime.tracking_algorithm);
    text.subject_lock = format_subject_lock_status(runtime);

    char inference_buffer[128] = {};
    std::snprintf(inference_buffer, sizeof(inference_buffer), "Last inference: %.2f ms", runtime.last_inference_ms);
    text.inference = inference_buffer;

    char capture_buffer[256] = {};
    std::snprintf(capture_buffer, sizeof(capture_buffer),
                  "Capture: %.1f fps, ONNX capture skip rate %.1f fps, avg %.2f ms (%s %ux%u)", runtime.capture_fps,
                  runtime.onnx_capture_skip_fps, runtime.capture_ms_avg, runtime.capture_source_format.c_str(),
                  runtime.capture_source_width, runtime.capture_source_height);
    text.capture = capture_buffer;

    char submit_buffer[128] = {};
    std::snprintf(submit_buffer, sizeof(submit_buffer), "Detection submit: %.1f fps", runtime.detection_submit_fps);
    text.detection_submit = submit_buffer;

    text.detections = std::string("Last detections: ") + std::to_string(runtime.last_detection_count);

    if (runtime.last_detection_timestamp_ns == 0) {
        text.detection_age = "Detection age: n/a";
    } else {
        char detection_age_buffer[192] = {};
        std::snprintf(detection_age_buffer, sizeof(detection_age_buffer),
                      "Detection age: %.0f ms (target interval: %u ms, result latency avg/max: %.0f/%.0f ms)",
                      runtime.detection_age_ms, runtime.detection_interval_ms, runtime.detection_result_latency_avg_ms,
                      runtime.detection_result_latency_max_ms);
        text.detection_age = detection_age_buffer;
    }
    text.tracker_state =
        std::string("Tracker prediction: ") + tracker_runtime_state_display(runtime.tracker_runtime_state);
    text.performance = format_performance_guidance(runtime);

    char interval_buffer[256] = {};
    std::snprintf(
        interval_buffer, sizeof(interval_buffer),
        "Detection intervals: configured=%u ms, effective=%u ms, burst target=%u ms, inference average=%.1f ms%s",
        runtime.detection_interval_ms, runtime.effective_detection_interval_ms, runtime.burst_target_interval_ms,
        runtime.smoothed_inference_ms, runtime.inference_budget_limited ? " (inference-budget-limited)" : "");
    text.intervals = interval_buffer;
    char confidence_buffer[192] = {};
    std::snprintf(confidence_buffer, sizeof(confidence_buffer),
                  "Confidence pipeline: detector candidate floor %.2f; low-confidence candidates=%zu, active "
                  "matches=%zu, locked matches=%zu",
                  runtime.detector_candidate_floor, runtime.tracker_diagnostics.low_confidence_candidates,
                  runtime.tracker_diagnostics.active_low_confidence_matched_updates,
                  runtime.tracker_diagnostics.locked_low_confidence_matched_updates);
    text.confidence_pipeline = confidence_buffer;
    char reacquisition_buffer[320] = {};
    std::snprintf(reacquisition_buffer, sizeof(reacquisition_buffer),
                  "Reacquisition: %s (%s); time since high-confidence confirmation=%s%u ms; last duration=%u ms; "
                  "successful=%u failed=%u; recently lost recovery=%s",
                  reacquisition_state_to_string(runtime.reacquisition_state), runtime.reacquisition_reason.c_str(),
                  runtime.last_high_confidence_confirmation_ns == 0 ? "n/a" : "",
                  runtime.time_since_high_confidence_confirmation_ms, runtime.reacquisition_last_duration_ms,
                  runtime.reacquisition_success_count, runtime.reacquisition_failure_count,
                  runtime.tracker_diagnostics.recently_lost_track_recovery_active ? "yes" : "no");
    text.reacquisition = reacquisition_buffer;

    text.tracks = std::string("Tracks: active=") + std::to_string(runtime.active_track_count) +
                  " lost=" + std::to_string(runtime.lost_track_count);
    if (runtime.active_track_count == 0) {
        text.tracker_stability = "Tracker stability: active confidence n/a";
    } else {
        char tracker_stability_buffer[256] = {};
        std::snprintf(tracker_stability_buffer, sizeof(tracker_stability_buffer),
                      "Tracker stability: active confidence %.2f, low-conf matches=%zu, occlusion hold=%s "
                      "(age %u ms), locked reacquired=%s",
                      runtime.active_track_confidence, runtime.tracker_diagnostics.low_confidence_matched_updates,
                      runtime.tracker_diagnostics.occlusion_hold_active ? "yes" : "no",
                      runtime.tracker_diagnostics.occlusion_hold_age_ms,
                      runtime.tracker_diagnostics.locked_subject_reacquired ? "yes" : "no");
        text.tracker_stability = tracker_stability_buffer;
    }
    text.crop = std::string("Current crop: ") + format_rect(runtime.current_crop);
    return text;
}

void apply_runtime_status_text(obs_properties_t* props, const RuntimeInfo& runtime) {
    if (props == nullptr) {
        return;
    }

    const RuntimeStatusText runtime_text = format_runtime_status_text(runtime);

    obs_property_t* status_prop = obs_properties_get(props, "runtime_status");
    if (status_prop != nullptr) {
        obs_property_set_description(status_prop, runtime_text.status.c_str());
        obs_property_text_set_info_type(status_prop, OBS_TEXT_INFO_NORMAL);
        if (runtime.status == RuntimeStatus::Error || runtime.status == RuntimeStatus::DetectorUnavailable ||
            runtime.status == RuntimeStatus::ModelMissing) {
            obs_property_text_set_info_type(status_prop, OBS_TEXT_INFO_ERROR);
        } else if (runtime.status == RuntimeStatus::NoFrameYet || runtime.status == RuntimeStatus::Starting) {
            obs_property_text_set_info_type(status_prop, OBS_TEXT_INFO_WARNING);
        }
    }

    const auto set_description = [props](const char* name, const std::string& description) {
        obs_property_t* property = obs_properties_get(props, name);
        if (property != nullptr) {
            obs_property_set_description(property, description.c_str());
        }
    };

    set_description("runtime_auto_framing_enabled", runtime_text.auto_framing_enabled);
    set_description("runtime_backend", runtime_text.processing);
    set_description("runtime_provider", runtime_text.provider);
    set_description("runtime_plugin_version", runtime_text.plugin_version);
    set_description("runtime_model_family", runtime_text.model_family);
    set_description("runtime_model_family_details", runtime_text.model_family);
    set_description("runtime_model_quality", runtime_text.model_quality);
    set_description("runtime_yolo26_model", runtime_text.yolo26_model);
    set_description("runtime_model_loaded", runtime_text.model_loaded);
    set_description("runtime_model_path", runtime_text.model_path);
    set_description("runtime_pose", runtime_text.pose);
    set_description("runtime_tracker", runtime_text.tracker);
    set_description("runtime_subject_lock", runtime_text.subject_lock);
    set_description("runtime_inference", runtime_text.inference);
    set_description("runtime_capture", runtime_text.capture);
    set_description("runtime_detection_submit", runtime_text.detection_submit);
    set_description("runtime_detections", runtime_text.detections);
    set_description("runtime_detection_age", runtime_text.detection_age);
    set_description("runtime_tracker_state", runtime_text.tracker_state);
    set_description("runtime_performance", runtime_text.performance);
    set_description("runtime_tracks", runtime_text.tracks);
    set_description("runtime_tracker_stability", runtime_text.tracker_stability);
    set_description("runtime_reacquisition", runtime_text.reacquisition);
    set_description("runtime_intervals", runtime_text.intervals);
    set_description("runtime_confidence_pipeline", runtime_text.confidence_pipeline);
    set_description("runtime_crop", runtime_text.crop);

    obs_property_t* performance_prop = obs_properties_get(props, "runtime_performance");
    if (performance_prop != nullptr) {
        const bool warn = runtime_text.performance != "Performance: OK";
        obs_property_text_set_info_type(performance_prop, warn ? OBS_TEXT_INFO_WARNING : OBS_TEXT_INFO_NORMAL);
    }
}

void apply_framing_properties(obs_properties_t* props, const AutoFramingFilter* filter) {
    const FramingState state = filter ? filter->framing_control.state() : FramingState::Tracking;
    const FrameSizeMismatch frame_size_mismatch =
        filter ? filter->frame_size_guard_mismatch.load(std::memory_order_relaxed) : FrameSizeMismatch::None;
    if (auto* status = obs_properties_get(props, framing_status_property))
        obs_property_set_description(status, text(framing_status_key(state, frame_size_mismatch)));
    for (const auto button : {FramingButton::Pause, FramingButton::Wide}) {
        const auto action = framing_button_action(button, state);
        if (auto* property = obs_properties_get(props, action.name))
            obs_property_set_description(property, text(action.label_key));
    }
}

template <FramingButton Button>
bool framing_button_clicked(obs_properties_t* props, obs_property_t*, void* data) noexcept {
    auto* filter = static_cast<AutoFramingFilter*>(data);
    if (!filter || !filter->framing_control.button(Button))
        return false;
    apply_framing_properties(props, filter);
    return true;
}

template <FramingCommand Command>
bool framing_hotkey_pressed(void* data, obs_hotkey_pair_id, obs_hotkey_t*, bool pressed) noexcept {
    auto* filter = static_cast<AutoFramingFilter*>(data);
    return filter->framing_control.hotkey(Command, pressed);
}

template <FramingCommand First, FramingCommand Second>
obs_hotkey_pair_id register_framing_hotkey_pair(AutoFramingFilter* filter) {
    constexpr auto first = framing_hotkey(First);
    constexpr auto second = framing_hotkey(Second);
    return obs_hotkey_pair_register_source(filter->source, first.name, text(first.description_key), second.name,
                                           text(second.description_key), framing_hotkey_pressed<First>,
                                           framing_hotkey_pressed<Second>, filter, filter);
}

bool refresh_runtime_status_clicked_impl(obs_properties_t* props, obs_property_t*, void* data) {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    apply_runtime_status_text(props, runtime_info_for(filter));
    apply_framing_properties(props, filter);
    return true;
}

bool refresh_runtime_status_clicked(obs_properties_t* props, obs_property_t* property, void* data) noexcept {
    return contain_callback_value<bool>([&] { return refresh_runtime_status_clicked_impl(props, property, data); },
                                        false, [](CallbackExceptionClass) noexcept {});
}

void populate_detection_model_list(obs_property_t* model_quality, ModelFamily family) {
    if (model_quality == nullptr) {
        return;
    }

    obs_property_list_clear(model_quality);
    if (family == ModelFamily::YoloExperimental) {
        obs_property_list_add_string(model_quality, text("DetectionModel.Yolo26sExperimental"), "yolo26s_experimental");
        obs_property_list_add_string(model_quality, text("DetectionModel.Yolo26mExperimental"), "yolo26m_experimental");
        obs_property_list_add_string(model_quality, text("DetectionModel.CustomYolo"), "custom_yolo");
        return;
    }

    obs_property_list_add_string(model_quality, text("DetectionModel.FastNano"), "fast_nano");
    obs_property_list_add_string(model_quality, text("DetectionModel.BalancedTiny"), "balanced_tiny");
    obs_property_list_add_string(model_quality, text("DetectionModel.AccurateSmall"), "accurate_small");
    obs_property_list_add_string(model_quality, text("DetectionModel.Custom"), "custom");
}

void apply_model_family_property_state(obs_properties_t* props, ModelFamily family) {
    if (props == nullptr) {
        return;
    }

    populate_detection_model_list(obs_properties_get(props, setting_keys::detector_model_quality), family);

    obs_property_t* warning = obs_properties_get(props, "yolo_experimental_warning");
    if (warning != nullptr) {
        obs_property_set_visible(warning, family == ModelFamily::YoloExperimental);
    }
}

bool model_family_modified_impl(void*, obs_properties_t* props, obs_property_t*, obs_data_t* settings) {
    if (settings == nullptr) {
        return false;
    }

    const ModelFamily family = model_family_from_string(obs_data_get_string(settings, setting_keys::model_family));
    apply_model_family_property_state(props, family);

    DetectorModelQuality quality =
        detector_model_quality_from_string(obs_data_get_string(settings, setting_keys::detector_model_quality));
    const DetectorModelQuality sanitized = sanitize_model_quality_for_family(family, quality);
    if (sanitized != quality) {
        obs_data_set_string(settings, setting_keys::detector_model_quality,
                            detector_model_quality_to_string(sanitized));
    }

    return true;
}

bool model_family_modified(void* data, obs_properties_t* props, obs_property_t* property,
                           obs_data_t* settings) noexcept {
    return contain_callback_value<bool>([&] { return model_family_modified_impl(data, props, property, settings); },
                                        false, [](CallbackExceptionClass) noexcept {});
}

bool user_preset_modified_impl(void* data, obs_properties_t* props, obs_property_t*, obs_data_t* settings) {
    if (settings == nullptr) {
        return false;
    }

    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    const char* selected_id = obs_data_get_string(settings, setting_keys::user_preset);
    if (selected_id == nullptr || selected_id[0] == '\0') {
        selected_id = default_user_preset_id_for_build();
    }

    if (filter != nullptr && filter->last_applied_user_preset == selected_id) {
        return false;
    }

    const UserPresetDefinition& preset = user_preset_for_id(selected_id, plugin_is_private_dev_lab_build());
    apply_user_preset_to_obs_data(settings, preset);
    apply_model_family_property_state(props, preset.model_family);

    if (filter != nullptr) {
        filter->last_applied_user_preset = preset.id;
    }

    return true;
}

bool user_preset_modified(void* data, obs_properties_t* props, obs_property_t* property,
                          obs_data_t* settings) noexcept {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    if (current_filter_faulted(filter)) {
        reassert_filter_fault_status(filter);
        return false;
    }
    return contain_callback_value<bool>([&] { return user_preset_modified_impl(data, props, property, settings); },
                                        false, [](CallbackExceptionClass) noexcept {});
}

AutoFramingSettings load_settings(obs_data_t* data, bool private_lab) {
    AutoFramingSettings settings = default_settings();
    settings.auto_framing_enabled = obs_data_get_bool(data, setting_keys::auto_framing_enabled);
    settings.tracking_speed = obs_data_get_double(data, setting_keys::tracking_speed);
    settings.tracking_algorithm =
        tracking_algorithm_from_string(obs_data_get_string(data, setting_keys::tracking_algorithm));
    settings.tracking_sensitivity =
        tracking_sensitivity_from_string(obs_data_get_string(data, setting_keys::tracking_sensitivity));
    settings.min_zoom = obs_data_get_double(data, setting_keys::min_zoom);
    settings.max_zoom = obs_data_get_double(data, setting_keys::max_zoom);
    settings.framing_preset = framing_preset_from_string(obs_data_get_string(data, setting_keys::framing_preset));
    settings.tracking_mode = tracking_mode_from_string(obs_data_get_string(data, setting_keys::tracking_mode));
    settings.detection_interval_ms = static_cast<uint32_t>(obs_data_get_int(data, setting_keys::detection_interval_ms));
    settings.dead_zone = obs_data_get_double(data, setting_keys::dead_zone);
    settings.debug_overlay = obs_data_get_bool(data, setting_keys::debug_overlay);
    settings.use_mock_detector = obs_data_get_bool(data, setting_keys::use_mock_detector);
    settings.detector_backend = detector_backend_from_string(obs_data_get_string(data, setting_keys::detector_backend));
    settings.model_family = model_family_from_string(obs_data_get_string(data, setting_keys::model_family));
    const bool has_model_quality = obs_data_has_user_value(data, setting_keys::detector_model_quality);
    settings.detector_model_quality =
        detector_model_quality_from_string(obs_data_get_string(data, setting_keys::detector_model_quality));
    settings.model_path = obs_data_get_string(data, setting_keys::model_path);
    // Older public collections recorded only a custom path. An explicit family marks the newer settings format.
    const bool legacy_model_path = private_lab || !obs_data_has_user_value(data, setting_keys::model_family);
    if (legacy_model_path && !has_model_quality && !settings.model_path.empty()) {
        settings.model_family = ModelFamily::YoloX;
        settings.detector_model_quality = DetectorModelQuality::Custom;
    }
    settings.detection_confidence = obs_data_get_double(data, setting_keys::detection_confidence);
    settings.detector_score_floor = obs_data_get_double(data, setting_keys::detector_score_floor);
    settings.nms_threshold = obs_data_get_double(data, setting_keys::nms_threshold);
    settings.bytetrack_track_high_thresh = obs_data_get_double(data, setting_keys::bytetrack_track_high_thresh);
    settings.bytetrack_track_low_thresh = obs_data_get_double(data, setting_keys::bytetrack_track_low_thresh);
    settings.pose_framing_mode =
        pose_framing_mode_from_string(obs_data_get_string(data, setting_keys::pose_framing_mode));
    settings.pose_model_quality =
        pose_model_quality_from_string(obs_data_get_string(data, setting_keys::pose_model_quality));
    settings.pose_model_path = obs_data_get_string(data, setting_keys::pose_model_path);
    settings.pose_interval_ms = static_cast<uint32_t>(obs_data_get_int(data, setting_keys::pose_interval_ms));
    settings.bytetrack_new_track_thresh = obs_data_get_double(data, setting_keys::bytetrack_new_track_thresh);
    settings.bytetrack_match_thresh = obs_data_get_double(data, setting_keys::bytetrack_match_thresh);
    settings.bytetrack_track_buffer_frames =
        static_cast<uint32_t>(obs_data_get_int(data, setting_keys::bytetrack_track_buffer_frames));
    settings.subject_lock_mode =
        subject_lock_mode_from_string(obs_data_get_string(data, setting_keys::subject_lock_mode));
    AutoFramingSettings sanitized = sanitize_settings(settings);
    if (!private_lab) {
        // The channel rules need the saved quality even when it does not match the saved family.
        sanitized.detector_model_quality = settings.detector_model_quality;
    }
    return sanitized;
}

AutoFramingSettings load_public_channel_settings(obs_data_t* data) {
    const char* preset_id = obs_data_get_string(data, setting_keys::user_preset);
    ChannelSettings result = normalize_channel_settings(load_settings(data, false), preset_id ? preset_id : "", false);
    if (!result.changed()) {
        return std::move(result.settings);
    }

    std::string changes;
    for (const ChannelSettingChange& change : result.changes) {
        const bool path = change.key == std::string_view(setting_keys::model_path) ||
                          change.key == std::string_view(setting_keys::pose_model_path);
        changes += " ";
        changes += change.key;
        changes += "=";
        changes += path ? (change.original.empty() ? "<empty>" : "<configured>") : change.original;
        changes += " -> ";
        changes += path ? (change.replacement.empty() ? "<empty>" : "<configured>") : change.replacement;
    }
    if (result.preset_replaced) {
        apply_user_preset_to_obs_data(data, user_preset_for_id(result.preset_id.c_str(), false));
    } else {
        for (const ChannelSettingChange& change : result.changes) {
            obs_data_set_string(data, change.key, change.replacement.c_str());
        }
    }
    blog(LOG_INFO, "[obs-auto-framing] public build replaced lab-only settings:%s", changes.c_str());
    return std::move(result.settings);
}

bool path_is_absolute(const std::string& path) {
    if (path.empty()) {
        return false;
    }

    if (path[0] == '/' || path[0] == '\\') {
        return true;
    }

    return path.size() > 2 && path[1] == ':' && (path[2] == '\\' || path[2] == '/');
}

bool file_exists(const std::string& path) { return !path.empty() && os_file_exists(path.c_str()); }

struct ModelResolution {
    std::string path;
    std::string detail;
    bool found = false;
};

std::string join_model_path(const std::string& directory, const char* filename) {
    if (directory.empty() || filename == nullptr || filename[0] == '\0') {
        return {};
    }

    const char last = directory.back();
    if (last == '/' || last == '\\') {
        return directory + filename;
    }
    return directory + "/" + filename;
}

ModelResolution resolve_custom_model_path(const std::string& configured_path, bool log_configured_missing) {
    if (configured_path.empty()) {
        return {{}, "Custom ONNX model path is empty.", false};
    }

    if (path_is_absolute(configured_path) && file_exists(configured_path)) {
        return {configured_path, "Using custom ONNX model path.", true};
    }

    if (!path_is_absolute(configured_path)) {
        char* module_relative_path = obs_module_file(configured_path.c_str());
        if (module_relative_path != nullptr) {
            std::string path = module_relative_path;
            bfree(module_relative_path);
            if (file_exists(path)) {
                return {path, "Using custom ONNX model path relative to the plugin data directory.", true};
            }
        }

        if (file_exists(configured_path)) {
            return {configured_path, "Using custom ONNX model path relative to OBS current working directory.", true};
        }
    }

    if (log_configured_missing) {
        blog(LOG_WARNING, "[obs-auto-framing] configured ONNX model path does not exist: %s", configured_path.c_str());
    }
    return {{}, "Custom ONNX model path was not found.", false};
}

ModelResolution resolve_model_path(const AutoFramingSettings& settings, bool log_configured_missing = true) {
    if (detector_model_quality_uses_custom_path(settings.detector_model_quality)) {
        return resolve_custom_model_path(settings.model_path, log_configured_missing);
    }

    const char* filename = detector_model_filename(settings.detector_model_quality);
    const std::string module_relative = std::string("models/") + filename;
    char* module_model_path = obs_module_file(module_relative.c_str());
    if (module_model_path != nullptr) {
        std::string path = module_model_path;
        bfree(module_model_path);
        if (file_exists(path)) {
            return {path, "Using bundled model from OBS plugin data directory.", true};
        }
    }

#ifdef DEFAULT_YOLOX_MODEL_DIR
    const std::string development_model_path = join_model_path(DEFAULT_YOLOX_MODEL_DIR, filename);
    if (file_exists(development_model_path)) {
        return {development_model_path, "Using development model path.", true};
    }
#endif

    if (settings.model_family == ModelFamily::YoloExperimental &&
        (settings.detector_model_quality == DetectorModelQuality::Yolo26sExperimental ||
         settings.detector_model_quality == DetectorModelQuality::Yolo26mExperimental)) {
        return {{}, detector_model_missing_detail(settings.model_family, settings.detector_model_quality), false};
    }

    return {{},
            std::string(detector_model_quality_display(settings.detector_model_quality)) + " model file was not found.",
            false};
}

ModelResolution resolve_pose_model_path(const AutoFramingSettings& settings, bool log_configured_missing) {
    if (pose_model_quality_uses_custom_path(settings.pose_model_quality)) {
        return resolve_custom_model_path(settings.pose_model_path, log_configured_missing);
    }
    const char* filename = pose_model_filename(settings.pose_model_quality);
    char* module_model_path = obs_module_file((std::string("models/") + filename).c_str());
    if (module_model_path != nullptr) {
        std::string path = module_model_path;
        bfree(module_model_path);
        if (file_exists(path))
            return {path, "Using bundled pose model.", true};
    }
#ifdef DEFAULT_YOLOX_MODEL_DIR
    const std::string development_path = join_model_path(DEFAULT_YOLOX_MODEL_DIR, filename);
    if (file_exists(development_path))
        return {development_path, "Using development pose model.", true};
#endif
    return {{}, pose_model_missing_detail(), false};
}

std::string pose_signature_for(const AutoFramingSettings& settings, const ModelResolution& model,
                               OnnxExecutionProvider provider, int device_id) {
    return std::string(onnx_execution_provider_log_name(provider)) + "|" + std::to_string(device_id) + "|" +
           pose_model_quality_to_string(settings.pose_model_quality) + "|" + model.path;
}

Frame crop_pose_roi(const Frame& source, const Rect& requested_roi,
                    const WorkerCancellationCoordinator* cancellation = nullptr) {
    if (cancellation != nullptr && cancellation->stop_requested())
        return {};
    const Rect roi =
        clamp_rect_to_size(requested_roi, {static_cast<float>(source.width), static_cast<float>(source.height)});
    Frame result;
    if (!source.has_rgba() || !roi.valid())
        return result;
    const uint32_t x = static_cast<uint32_t>(roi.x), y = static_cast<uint32_t>(roi.y);
    const uint32_t width = static_cast<uint32_t>(roi.width), height = static_cast<uint32_t>(roi.height);
    if (!ensure_frame_rgba_buffer(result, width, height, width * 4, source.timestamp_ns))
        return {};
    result.capture_monotonic_ns = source.capture_monotonic_ns;
    for (uint32_t row = 0; row < height; ++row) {
        if (cancellation != nullptr && cancellation->stop_requested())
            return {};
        std::memcpy(result.rgba.data() + static_cast<size_t>(row) * result.rgba_stride,
                    source.rgba.data() + static_cast<size_t>(y + row) * source.rgba_stride + static_cast<size_t>(x) * 4,
                    static_cast<size_t>(width) * 4);
    }
    return result;
}

std::string signature_for(const AutoFramingSettings& settings) {
    const std::string resolved_model_path =
        detector_backend_uses_onnx(settings.detector_backend) ? resolve_model_path(settings, false).path : "";
    return detector_signature_for_settings(settings, resolved_model_path);
}

bool detector_settings_changed(const AutoFramingSettings& previous, const AutoFramingSettings& current) {
    return previous.detector_backend != current.detector_backend || previous.model_family != current.model_family ||
           previous.detector_model_quality != current.detector_model_quality ||
           previous.model_path != current.model_path || previous.detection_confidence != current.detection_confidence ||
           previous.detector_score_floor != current.detector_score_floor ||
           previous.nms_threshold != current.nms_threshold;
}

bool tracking_state_settings_changed(const AutoFramingSettings& previous, const AutoFramingSettings& current) {
    return previous.tracking_algorithm != current.tracking_algorithm ||
           previous.tracking_sensitivity != current.tracking_sensitivity ||
           previous.bytetrack_track_high_thresh != current.bytetrack_track_high_thresh ||
           previous.bytetrack_track_low_thresh != current.bytetrack_track_low_thresh ||
           previous.bytetrack_new_track_thresh != current.bytetrack_new_track_thresh ||
           previous.bytetrack_match_thresh != current.bytetrack_match_thresh ||
           previous.bytetrack_track_buffer_frames != current.bytetrack_track_buffer_frames ||
           previous.tracking_mode != current.tracking_mode || previous.framing_preset != current.framing_preset ||
           previous.min_zoom != current.min_zoom || previous.max_zoom != current.max_zoom ||
           previous.tracking_speed != current.tracking_speed || previous.dead_zone != current.dead_zone;
}

bool pose_settings_changed(const AutoFramingSettings& previous, const AutoFramingSettings& current) {
    return previous.pose_framing_mode != current.pose_framing_mode ||
           previous.pose_model_quality != current.pose_model_quality ||
           previous.pose_model_path != current.pose_model_path ||
           previous.pose_interval_ms != current.pose_interval_ms ||
           previous.detector_backend != current.detector_backend;
}

void request_worker_session_reset(AutoFramingFilter* filter, uint64_t generation, WorkerSessionReset reset) {
    {
        std::lock_guard<std::mutex> worker_lock(filter->worker_mutex);
        if (current_worker_stopping(filter))
            return;
        filter->pending_frame = {};
        filter->pending_settings = {};
        filter->pending_frame_available = false;
        filter->pending_generation = 0;
        filter->session_coordinator.request(generation, reset);
    }
    filter->worker_cv.notify_one();
}

void reset_pose_state(AutoFramingFilter* filter, const AutoFramingSettings& settings, uint64_t generation,
                      const char* reason, bool reset_estimator) {
    if (filter == nullptr || current_worker_stopping(filter))
        return;
    // The generation was advanced while publishing the settings snapshot. This barrier can wait only for a short
    // state publication; sessions and inference are never protected by it.
    filter->publication_gate.wait_for_publications();
    const bool pose_model_loaded = !reset_estimator && filter->pose_model_available.load(std::memory_order_acquire);
    if (reset_estimator)
        filter->pose_model_available.store(false, std::memory_order_release);
    request_worker_session_reset(filter, generation,
                                 reset_estimator ? WorkerSessionReset::PoseOnly : WorkerSessionReset::None);
    if (current_worker_stopping(filter))
        return;
    filter->pose_timing.reset();
    {
        std::lock_guard<std::mutex> tracking_lock(filter->tracking_mutex);
        filter->pose_stabilizer.fallback_now(reason);
    }
    std::lock_guard<std::mutex> runtime_lock(filter->runtime_mutex);
    filter->runtime.pose_state = settings.pose_framing_mode == PoseFramingMode::Off ? "inactive" : "fallback";
    filter->runtime.pose_model_loaded = pose_model_loaded;
    filter->runtime.last_pose_inference_ms = 0.0;
    filter->runtime.smoothed_pose_inference_ms = 0.0;
    filter->runtime.pose_acquisition_count = 0;
    filter->runtime.pose_associated_track_id = -1;
    filter->runtime.pose_anchor_method = "track box fallback";
    filter->runtime.pose_reason = reason;
}

void reset_tracking_state(AutoFramingFilter* filter, const AutoFramingSettings& settings, uint64_t generation,
                          WorkerSessionReset session_reset) {
    if (filter == nullptr || current_worker_stopping(filter)) {
        return;
    }

    filter->publication_gate.wait_for_publications();
    const bool reset_detector = session_reset == WorkerSessionReset::DetectorAndPose;
    if (session_reset != WorkerSessionReset::None)
        filter->pose_model_available.store(false, std::memory_order_release);
    if (reset_detector) {
        filter->detector_available.store(false, std::memory_order_release);
        filter->captured_frame_logged.store(false, std::memory_order_relaxed);
        filter->unsupported_frame_logged.store(false, std::memory_order_relaxed);
    }
    const bool cached_pose_model_loaded = filter->pose_model_available.load(std::memory_order_acquire);
    const FramingState operator_state = filter->framing_control.state();
    const bool retain_crop = retains_crop_on_reset(operator_state);

    {
        std::lock_guard<std::mutex> worker_lock(filter->worker_mutex);
        if (current_worker_stopping(filter))
            return;
        filter->pending_frame = {};
        filter->pending_settings = {};
        filter->pending_frame_available = false;
        filter->pending_generation = 0;
        filter->last_submit_ns.store(0, std::memory_order_relaxed);
        filter->last_detection_age_log_ns = 0;
        filter->last_processed_detection_timestamp_ns = 0;
        filter->session_coordinator.request(generation, session_reset);
    }
    filter->worker_cv.notify_one();
    filter->pose_timing.reset();

    {
        std::lock_guard<std::mutex> frame_lock(filter->latest_frame_mutex);
        if (reset_detector) {
            filter->latest_frame = {};
            filter->has_latest_frame = false;
            filter->latest_frame_capture_ns = 0;
        }
    }

    {
        std::lock_guard<std::mutex> detection_lock(filter->detection_result_mutex);
        filter->latest_detections.clear();
        filter->latest_detection_frame_width = 0;
        filter->latest_detection_frame_height = 0;
        filter->latest_detection_timestamp_ns = 0;
        filter->latest_detection_generation = 0;
        filter->latest_detection_available = false;
    }

    {
        std::lock_guard<std::mutex> tracking_lock(filter->tracking_mutex);
        filter->iou_tracker.reset();
        filter->bytetrack_tracker.reset();
        ++filter->tracker_reset_count;
        filter->tracks.clear();
        filter->debug_tracks.clear();
        reset_subject_lock(filter->subject_lock);
        filter->crop_controller.reset(operator_state);
        filter->presenter_motion_estimator.reset();
        filter->presenter_body_estimator.reset();
        filter->pose_target_box = {};
        filter->pose_target_track_id = -1;
        filter->pose_stabilizer.reset("pipeline reset");
        filter->pose_source_width = 0;
        filter->pose_source_height = 0;
        if (!retain_crop) {
            filter->crop_x.store(0.0f, std::memory_order_relaxed);
            filter->crop_y.store(0.0f, std::memory_order_relaxed);
            filter->crop_width.store(0.0f, std::memory_order_relaxed);
            filter->crop_height.store(0.0f, std::memory_order_relaxed);
        }
    }

    {
        std::lock_guard<std::mutex> debug_lock(filter->debug_mutex);
        filter->debug_data = {};
    }

    {
        std::lock_guard<std::mutex> performance_lock(filter->performance_mutex);
        filter->performance = {};
    }

    publish_ordinary_runtime_status(filter, [&] {
        filter->runtime.last_inference_ms = 0.0;
        filter->runtime.last_detection_count = 0;
        filter->runtime.auto_framing_enabled = settings.auto_framing_enabled;
        filter->runtime.capture_fps = 0.0;
        filter->runtime.detection_submit_fps = 0.0;
        filter->runtime.onnx_capture_skip_fps = 0.0;
        filter->runtime.capture_ms_avg = 0.0;
        filter->runtime.detection_result_latency_avg_ms = 0.0;
        filter->runtime.detection_result_latency_max_ms = 0.0;
        filter->runtime.capture_source_format = "n/a";
        filter->runtime.capture_source_width = 0;
        filter->runtime.capture_source_height = 0;
        filter->runtime.last_detection_timestamp_ns = 0;
        filter->runtime.last_consumed_ns = 0;
        filter->runtime.detection_age_ms = 0.0;
        filter->runtime.detection_interval_ms = settings.detection_interval_ms;
        filter->runtime.effective_detection_interval_ms = settings.detection_interval_ms;
        filter->runtime.burst_target_interval_ms = 0;
        filter->runtime.smoothed_inference_ms = 0.0;
        filter->runtime.inference_budget_limited = false;
        filter->runtime.reacquisition_state = ReacquisitionState::Stable;
        filter->runtime.reacquisition_reason = "stable tracking";
        filter->runtime.last_high_confidence_confirmation_ns = 0;
        filter->runtime.time_since_high_confidence_confirmation_ms = 0;
        filter->runtime.detector_candidate_floor = detector_candidate_floor_for_settings(settings);
        filter->runtime.reacquisition_last_duration_ms = 0;
        filter->runtime.reacquisition_success_count = 0;
        filter->runtime.reacquisition_failure_count = 0;
        filter->runtime.tracker_runtime_state = TrackerRuntimeState::Predicting;
        filter->runtime.active_track_count = 0;
        filter->runtime.lost_track_count = 0;
        filter->runtime.active_track_confidence = 0.0f;
        filter->runtime.tracker_diagnostics = {};
        filter->runtime.model_family = settings.model_family;
        filter->runtime.detector_model_quality = settings.detector_model_quality;
        filter->runtime.tracking_algorithm = settings.tracking_algorithm;
        filter->runtime.subject_lock_mode = settings.subject_lock_mode;
        filter->runtime.locked_track_ids.clear();
        filter->runtime.subject_lock_lost = false;
        filter->runtime.ignored_detection_count = 0;
        if (!retain_crop) {
            filter->runtime.current_crop = framing_full_crop(
                {static_cast<float>(filter->runtime.source_width), static_cast<float>(filter->runtime.source_height)});
        }
        filter->runtime.pose_framing_mode = settings.pose_framing_mode;
        filter->runtime.pose_state = settings.pose_framing_mode == PoseFramingMode::Auto ? "acquiring" : "inactive";
        if (!cached_pose_model_loaded) {
            filter->runtime.pose_model_path.clear();
        }
        filter->runtime.pose_model_loaded = cached_pose_model_loaded;
        filter->runtime.last_pose_inference_ms = 0.0;
        filter->runtime.smoothed_pose_inference_ms = 0.0;
        filter->runtime.pose_configured_interval_ms = settings.pose_interval_ms;
        filter->runtime.pose_effective_interval_ms = settings.pose_interval_ms;
        filter->runtime.pose_instances = 0;
        filter->runtime.pose_associated_track_id = -1;
        filter->runtime.pose_acquisition_count = 0;
        filter->runtime.pose_hold_age_ms = 0;
        filter->runtime.pose_result_age_ms = 0.0;
        filter->runtime.pose_anchor_method = "track box fallback";
        filter->runtime.pose_reason = "pipeline reset";
        if (reset_detector) {
            filter->runtime.model_loaded = false;
            filter->runtime.model_path.clear();
            filter->runtime.detector_gpu.clear();
            filter->runtime.detector_fallback_reason = DirectMlFallbackReason::None;
        }
        filter->runtime.status = RuntimeStatus::NoFrameYet;
        filter->runtime.status_detail = reset_detector ? "Detector settings changed; waiting for a new frame."
                                                       : "Tracking settings changed; waiting for a new frame.";
    });
    {
        std::lock_guard<std::mutex> adaptive_lock(filter->reacquisition_mutex);
        filter->reacquisition = {};
        filter->smoothed_inference_ms = 0.0;
    }
}

void mark_auto_framing_disabled(AutoFramingFilter* filter) {
    if (filter == nullptr) {
        return;
    }

    publish_ordinary_runtime_status(filter, [&] {
        filter->runtime.auto_framing_enabled = false;
        filter->runtime.status = RuntimeStatus::Disabled;
        filter->runtime.status_detail = "Auto framing disabled.";
        filter->runtime.last_detection_timestamp_ns = 0;
        filter->runtime.last_consumed_ns = 0;
        filter->runtime.detection_age_ms = 0.0;
        filter->runtime.tracker_runtime_state = TrackerRuntimeState::Predicting;
        filter->runtime.active_track_count = 0;
        filter->runtime.lost_track_count = 0;
        filter->runtime.active_track_confidence = 0.0f;
        filter->runtime.tracker_diagnostics = {};
        filter->runtime.operator_state = FramingState::Tracking;
        filter->runtime.source_width = filter->source_width.load(std::memory_order_relaxed);
        filter->runtime.source_height = filter->source_height.load(std::memory_order_relaxed);
        filter->runtime.current_crop = framing_full_crop(
            {static_cast<float>(filter->runtime.source_width), static_cast<float>(filter->runtime.source_height)});
    });
}

void mark_auto_framing_enabled(AutoFramingFilter* filter, std::string detail) {
    if (filter == nullptr) {
        return;
    }

    publish_ordinary_runtime_status(filter, [&] {
        filter->runtime.auto_framing_enabled = true;
        filter->runtime.status = RuntimeStatus::NoFrameYet;
        filter->runtime.status_detail = std::move(detail);
    });
}

bool worker_state_is_current(const AutoFramingFilter* filter, uint64_t generation) noexcept {
    return filter != nullptr && !current_filter_faulted(filter) && !current_worker_stopping(filter) &&
           generation == filter->publication_gate.current_generation();
}

template <typename Publisher>
bool publish_worker_state(AutoFramingFilter* filter, uint64_t generation, Publisher&& publisher) {
    return filter->publication_gate.publish_if_current(
        generation, [filter]() noexcept { return current_filter_faulted(filter) || current_worker_stopping(filter); },
        std::forward<Publisher>(publisher));
}

struct DetectorBuildResult {
    std::unique_ptr<PersonDetector> detector;
    std::string model_path;
    std::string detail;
    RuntimeStatus status = RuntimeStatus::DetectorUnavailable;
    bool available = false;
    bool model_loaded = false;
    int device_id = 0;
    std::string detector_gpu;
    bool directml_start_failed = false;
    std::string gpu_name{};
};

DetectorBuildResult make_detector(const AutoFramingSettings& settings, DetectorBackend backend,
                                  bool fail_directml_start) {
    if (backend == DetectorBackend::Mock) {
        auto detector = std::make_unique<MockPersonDetector>();
        detector->set_enabled(true);
        return {std::move(detector), {}, "Mock detector is running.", RuntimeStatus::Running, true, false, 0, {}};
    }

    const ModelResolution model = resolve_model_path(settings);
    if (!model.found) {
        return {
            std::make_unique<NullPersonDetector>(), {}, model.detail, RuntimeStatus::ModelMissing, false, false, 0, {}};
    }

    OnnxPersonDetectorConfig config;
    config.model_path = model.path;
    config.model_family = settings.model_family;
    config.model_variant = detector_model_quality_display(settings.detector_model_quality);
    config.execution_provider = onnx_execution_provider_for(backend);
    std::string detector_gpu;
    std::string gpu_name;
    if (config.execution_provider == OnnxExecutionProvider::DirectMl) {
        if (fail_directml_start) {
            return {std::make_unique<NullPersonDetector>(),
                    model.path,
                    directml_lab_init_error(),
                    RuntimeStatus::DetectorUnavailable,
                    false,
                    false,
                    0,
                    {},
                    true};
        }
        DirectMlDeviceRequest request;
        obs_video_info video{};
        if (obs_get_video_info(&video))
            request.obs_adapter_index = video.adapter;
        if (plugin_is_private_dev_lab_build()) {
            if (const char* override_luid = std::getenv("OBS_AUTO_FRAMING_LAB_DIRECTML_LUID"))
                request.override_luid = parse_directml_luid(override_luid);
        }
        const auto list = list_directml_devices();
        auto choice = choose_directml_device(list.devices, request);
        if (!list.error.empty())
            choice.note += "; DirectML device query failed: " + list.error;
        config.device_id = choice.device_id;
        detector_gpu = directml_device_status_text(choice);
        if (choice.device)
            gpu_name = choice.device->description;
        blog(LOG_INFO, "[obs-auto-framing] %s", directml_device_log_message(choice, list.devices).c_str());
    }
    config.score_floor = detector_score_floor_for(settings);
    config.nms_threshold = static_cast<float>(settings.nms_threshold);
    config.min_person_class_score = 0.25f;
    config.min_person_class_margin = 0.10f;
    config.require_person_best_class = false;

    auto detector = std::make_unique<OnnxPersonDetector>(config);
    if (detector->ready()) {
        std::string detail = detector_backend_display(backend);
        detail += " detector is running.";
        return {std::move(detector),
                model.path,
                std::move(detail),
                RuntimeStatus::Running,
                true,
                true,
                config.device_id,
                std::move(detector_gpu),
                false,
                std::move(gpu_name)};
    }

    const std::string& error = detector->error();
    // The detector wraps provider and session startup errors. Path and model contract errors use their own diagnostics.
    const bool directml_start_failed = config.execution_provider == OnnxExecutionProvider::DirectMl &&
                                       error.find("ONNX Runtime DirectML initialization failed.") == 0;
    return {std::make_unique<NullPersonDetector>(),
            model.path,
            error,
            RuntimeStatus::DetectorUnavailable,
            false,
            false,
            config.device_id,
            std::move(detector_gpu),
            directml_start_failed,
            std::move(gpu_name)};
}

void detection_worker_loop_impl(AutoFramingFilter* filter) {
    blog(LOG_INFO, "[obs-auto-framing] detection worker started");

    // Sessions and their applied signatures are exclusively owned by this thread. They are destroyed on this thread
    // after the loop returns; callbacks communicate only through generation-tagged control requests.
    std::unique_ptr<PersonDetector> detector;
    std::unique_ptr<PoseEstimator> pose_estimator;
    std::string detector_signature;
    std::string pose_signature;
    bool detector_session_available = false;
    OnnxExecutionProvider detector_provider = OnnxExecutionProvider::Cpu;
    int detector_device_id = 0;
    DirectMlFallbackPolicy directml_policy;
    auto recovery_action = DirectMlFallbackAction::None;
    auto fallback_reason = DirectMlFallbackReason::None;
    std::optional<DetectorBuildResult> pending_detector;

    DirectMlLabFault lab_fault;
    if (plugin_is_private_dev_lab_build()) {
        if (const char* fault = std::getenv("OBS_AUTO_FRAMING_LAB_DIRECTML_FAULT"))
            lab_fault = DirectMlLabFault::parse(fault);
        if (lab_fault.mode == DirectMlLabFault::Mode::Invalid)
            blog(LOG_WARNING, "%s", directml_invalid_lab_fault_log());
    }
    uint64_t directml_calls = 0;
    FailureLogLimiter lab_failure_logs;
    SourceFrameSnapshot source_snapshot;
    Frame frame; // Worker-owned RGBA storage is reused, never swapped with pending work.
    for (;;) {
        AutoFramingSettings settings;
        uint64_t frame_generation = 0;
        WorkerSessionRequest session_request;
        bool have_frame = false;

        {
            std::unique_lock<std::mutex> lock(filter->worker_mutex);
            filter->worker_cv.wait(lock, [filter] {
                return current_worker_stopping(filter) || filter->pending_frame_available ||
                       filter->session_coordinator.pending();
            });
            session_request = filter->session_coordinator.take();
            if (current_worker_stopping(filter)) {
                blog(LOG_INFO, "[obs-auto-framing] detection worker stopped");
                return;
            }

            if (filter->pending_frame_available) {
                std::swap(source_snapshot, filter->pending_frame);
                settings = filter->pending_settings;
                frame_generation = filter->pending_generation;
                filter->pending_settings = {};
                filter->pending_frame_available = false;
                filter->pending_generation = 0;
                have_frame = true;
            }
        }

        if (session_request.pending) {
            if (session_request.reset == WorkerSessionReset::DetectorAndPose) {
                detector.reset();
                pending_detector.reset();
                detector_signature.clear();
                detector_session_available = false;
                detector_device_id = 0;
                pose_estimator.reset();
                pose_signature.clear();
            } else if (session_request.reset == WorkerSessionReset::PoseOnly) {
                pose_estimator.reset();
                pose_signature.clear();
            }
        }

        if (!have_frame)
            continue;
        if (!settings.auto_framing_enabled || current_filter_faulted(filter) || current_worker_stopping(filter) ||
            frame_generation != filter->publication_gate.current_generation()) {
            continue;
        }

        const std::string requested_detector_signature = signature_for(settings);
        if (current_worker_stopping(filter))
            continue;
        if (detector_signature != requested_detector_signature) {
            detector.reset();
            pending_detector.reset();
            detector_signature = requested_detector_signature;
            directml_policy.reset();
            recovery_action = DirectMlFallbackAction::None;
            fallback_reason = DirectMlFallbackReason::None;
        }
        if (detector == nullptr) {
            const bool rebuilding = recovery_action == DirectMlFallbackAction::RebuildDirectMl;
            auto backend = fallback_reason == DirectMlFallbackReason::None ? settings.detector_backend
                                                                           : DetectorBackend::OnnxRuntimeCpu;
            if (!pending_detector) {
                if (backend == DetectorBackend::OnnxRuntimeDirectMl &&
                    !publish_worker_state(filter, frame_generation, [&] {
                        filter->detector_available.store(false, std::memory_order_release);
                        set_runtime_detector_state(filter, settings.detector_backend, settings.model_family,
                                                   settings.detector_model_quality, {}, false, RuntimeStatus::Starting,
                                                   directml_starting_detail(rebuilding), {}, fallback_reason);
                    }))
                    continue;
                pending_detector = make_detector(settings, backend, lab_fault.fails_start());
            }
            // A tracking-only generation change can delay publication. Keep the unpublished session for the same
            // detector signature so one recovery attempt cannot recreate DirectML twice.
            if (!worker_state_is_current(filter, frame_generation))
                continue;
            if (pending_detector->directml_start_failed) {
                const auto action = directml_policy.on_start_failure();
                fallback_reason = DirectMlFallbackReason::InitializationFailed;
                blog(LOG_WARNING, "%s",
                     directml_fallback_log(fallback_reason, action, pending_detector->detail).c_str());
                backend = DetectorBackend::OnnxRuntimeCpu;
                pending_detector = make_detector(settings, backend, false);
            }
            auto& candidate = *pending_detector;
            const auto provider = onnx_execution_provider_for(backend);
            if (detector_provider != provider || detector_device_id != candidate.device_id) {
                pose_estimator.reset();
                pose_signature.clear();
            }
            const bool candidate_available = candidate.available;
            const RuntimeStatus candidate_status = candidate.status;
            const bool installed = publish_worker_state(filter, frame_generation, [&] {
                detector = std::move(candidate.detector);
                detector_session_available = candidate.available;
                detector_provider = provider;
                detector_device_id = candidate.device_id;
                filter->detector_available.store(candidate.available, std::memory_order_release);
                if (pose_estimator == nullptr)
                    filter->pose_model_available.store(false, std::memory_order_release);
                set_runtime_detector_state(
                    filter, settings.detector_backend, settings.model_family, settings.detector_model_quality,
                    std::move(candidate.model_path), candidate.model_loaded, candidate.status,
                    candidate.available && fallback_reason != DirectMlFallbackReason::None
                        ? directml_cpu_running_detail()
                        : std::move(candidate.detail),
                    std::move(candidate.detector_gpu), fallback_reason, std::move(candidate.gpu_name));
            });
            if (!installed)
                continue;
            pending_detector.reset();
            recovery_action = DirectMlFallbackAction::None;
            if (!worker_state_is_current(filter, frame_generation)) {
                if (current_filter_faulted(filter))
                    filter->detector_available.store(false, std::memory_order_release);
                continue;
            }
            if (rebuilding && detector_session_available && detector_provider == OnnxExecutionProvider::DirectMl)
                blog(LOG_INFO, "%s", directml_rebuilt_log());
            const auto generation = static_cast<unsigned long long>(frame_generation);
            if (candidate_available) {
                blog(LOG_INFO,
                     "[obs-auto-framing] detector initialized for generation=%llu backend=%s model_family=%s "
                     "model_variant=%s",
                     generation, detector_backend_display(backend), model_family_display(settings.model_family),
                     detector_model_quality_display(settings.detector_model_quality));
            } else if (candidate_status == RuntimeStatus::ModelMissing) {
                blog(LOG_WARNING, "%s",
                     detector_model_missing_log(generation, settings.model_family, settings.detector_model_quality)
                         .c_str());
            } else {
                blog(LOG_WARNING, "%s",
                     detector_unavailable_log(generation, backend, settings.model_family,
                                              settings.detector_model_quality)
                         .c_str());
            }
        }

        filter->detector_worker_busy.store(true, std::memory_order_release);
        if (current_worker_stopping(filter)) {
            filter->detector_worker_busy.store(false, std::memory_order_release);
            continue;
        }
        // Conversion runs outside every lock and is excluded from inference_ms.
        const uint64_t convert_start_ns = os_gettime_ns();
        if (!convert_source_frame_snapshot_to_rgba(source_snapshot, frame)) {
            filter->detector_worker_busy.store(false, std::memory_order_release);
            publish_worker_state(filter, frame_generation, [&] {
                set_runtime_status(filter, RuntimeStatus::Error, "Captured source frame conversion failed.");
            });
            continue;
        }
        const double convert_ms = static_cast<double>(os_gettime_ns() - convert_start_ns) / 1000000.0;
        {
            std::lock_guard<std::mutex> lock(filter->performance_mutex);
            filter->performance.convert_ms_avg = filter->performance.convert_ms_avg <= 0.0
                                                     ? convert_ms
                                                     : filter->performance.convert_ms_avg * 0.8 + convert_ms * 0.2;
        }
        const uint64_t detector_start_ns = os_gettime_ns();
        const bool using_directml = detector_session_available && detector_provider == OnnxExecutionProvider::DirectMl;
        const bool inject_failure = using_directml && lab_fault.fails_inference(++directml_calls);
        std::vector<Detection> detections;
        std::string detector_runtime_error;
        if (inject_failure) {
            detector_runtime_error = directml_lab_run_error();
            if (const auto suppressed = lab_failure_logs.on_failure(detector_start_ns))
                blog(LOG_ERROR, "%s", onnx_inference_failure_log(detector_runtime_error, *suppressed).c_str());
        } else {
            detections = detector->detect(frame, &filter->worker_cancellation);
            if (detector_backend_uses_onnx(settings.detector_backend) && detector_session_available)
                detector_runtime_error = static_cast<const OnnxPersonDetector&>(*detector).error();
        }
        if (current_worker_stopping(filter)) {
            filter->detector_worker_busy.store(false, std::memory_order_release);
            continue;
        }
        const uint64_t detector_end_ns = os_gettime_ns();
        filter->detector_worker_busy.store(false, std::memory_order_release);
        const double inference_ms = static_cast<double>(detector_end_ns - detector_start_ns) / 1000000.0;
        const size_t detection_count = detections.size();

        // The authoritative detector result must be observable before any optional pose work begins.
        if (!worker_state_is_current(filter, frame_generation)) {
            if (current_filter_faulted(filter)) {
                filter->detector_available.store(false, std::memory_order_release);
                filter->fault_status_pending.store(true, std::memory_order_release);
            }
            continue;
        }

        DetectionPoseDelivery delivery;
        delivery.mark_detector_complete(inference_ms);
        if (!publish_worker_state(filter, frame_generation,
                                  [&] { set_runtime_inference_stats(filter, inference_ms, detection_count); }))
            continue;
        if (!detector_runtime_error.empty()) {
            if (!publish_worker_state(filter, frame_generation, [&] {
                    set_runtime_status(filter, RuntimeStatus::Error, detector_runtime_error);
                }))
                continue;
        } else if (detector_backend_uses_onnx(settings.detector_backend) && detector_session_available) {
            std::string detail =
                fallback_reason == DirectMlFallbackReason::None
                    ? std::string(detector_backend_display(settings.detector_backend)) + " detector is running."
                    : directml_cpu_running_detail();
            if (!publish_worker_state(filter, frame_generation,
                                      [&] { set_runtime_status(filter, RuntimeStatus::Running, std::move(detail)); }))
                continue;
        }

        if (!publish_worker_state(filter, frame_generation, [&] {
                std::lock_guard<std::mutex> lock(filter->detection_result_mutex);
                filter->latest_detections = std::move(detections);
                filter->latest_detection_frame_width = frame.width;
                filter->latest_detection_frame_height = frame.height;
                filter->latest_detection_timestamp_ns = frame.capture_monotonic_ns;
                filter->latest_detection_generation = frame_generation;
                filter->latest_detection_available = true;
            }))
            continue;
        delivery.mark_detector_published();

        if (using_directml) {
            const bool provider_failed =
                !detector_runtime_error.empty() && detector_runtime_error.find("ONNX model contract") != 0;
            recovery_action = directml_policy.on_inference(!provider_failed);
            if (recovery_action != DirectMlFallbackAction::None) {
                const auto trigger = DirectMlFallbackReason::RepeatedInferenceFailures;
                blog(LOG_WARNING, "%s",
                     directml_fallback_log(trigger, recovery_action, detector_runtime_error).c_str());
                if (recovery_action == DirectMlFallbackAction::FallBackToCpu)
                    fallback_reason = trigger;
                detector.reset();
                continue;
            }
        }

        // Pose is auxiliary composition data. It runs only after publication and yields immediately to a waiting
        // detector frame.
        PoseSchedulingState schedule;
        schedule.enabled = settings.pose_framing_mode == PoseFramingMode::Auto;
        schedule.presenter_mode = settings.tracking_mode == TrackingMode::Presenter;
        Rect track_box;
        int track_id = -1;
        {
            std::lock_guard<std::mutex> tracking_lock(filter->tracking_mutex);
            track_box = filter->pose_target_box;
            track_id = filter->pose_target_track_id;
        }
        bool detector_frame_pending = false;
        {
            std::lock_guard<std::mutex> worker_lock(filter->worker_mutex);
            detector_frame_pending = filter->pending_frame_available;
        }
        const RuntimeInfo pose_runtime = runtime_info_for(filter);
        schedule.presenter_available = track_id >= 0 && track_box.valid() && !pose_runtime.subject_lock_lost;
        schedule.model_ready = true; // Creation is attempted once per signature below; failure is cached.
        schedule.detector_busy = detector_frame_pending;
        schedule.pending = detector_frame_pending;
        schedule.adaptive_reacquisition = pose_runtime.reacquisition_state != ReacquisitionState::Stable;
        schedule.detector_stale =
            pose_runtime.last_detection_timestamp_ns != 0 &&
            pose_runtime.detection_age_ms > stale_detection_age_threshold_ms(settings.detection_interval_ms);
        schedule.now_ns = os_gettime_ns();
        PoseTimingSnapshot pose_timing = filter->pose_timing.snapshot();
        schedule.last_submit_ns = pose_timing.last_submit_ns;
        schedule.effective_interval_ms = effective_pose_interval_ms(pose_timing, settings.pose_interval_ms);
        PoseSkipReason skip_reason = pose_skip_reason(schedule);
        PoseResult pose_result;
        double pose_ms = 0.0;
        bool pose_attempted = false;
        // Readiness is a cached estimator property, not a per-inference result. This snapshot deliberately
        // survives ordinary scheduling skips such as interval throttling or detector priority.
        bool pose_model_loaded = pose_estimator != nullptr && pose_estimator->ready();
        if (current_worker_stopping(filter))
            continue;
        // Disabled pose never consumes the model path, so avoid filesystem checks.
        // The per-cycle check is silent. Log a missing model once per pose signature.
        ModelResolution pose_model;
        if (schedule.enabled)
            pose_model = resolve_pose_model_path(settings, false);

        if (skip_reason == PoseSkipReason::None && delivery.begin_pose()) {
            // Recheck immediately before initialization/inference so fresh detection work and reacquisition always win.
            {
                std::lock_guard<std::mutex> worker_lock(filter->worker_mutex);
                detector_frame_pending = filter->pending_frame_available;
            }
            const RuntimeInfo latest_runtime = runtime_info_for(filter);
            if (detector_frame_pending) {
                skip_reason = PoseSkipReason::DetectorFramePending;
            } else if (latest_runtime.reacquisition_state != ReacquisitionState::Stable) {
                skip_reason = PoseSkipReason::ReacquisitionActive;
            } else if (latest_runtime.subject_lock_lost || track_id < 0 || !track_box.valid()) {
                skip_reason = PoseSkipReason::NoPresenter;
            } else {
                const std::string requested_pose_signature =
                    pose_signature_for(settings, pose_model, detector_provider, detector_device_id);
                if (pose_signature != requested_pose_signature) {
                    std::unique_ptr<PoseEstimator> candidate;
                    if (pose_model.found) {
                        OnnxPoseEstimatorConfig config;
                        config.model_path = pose_model.path;
                        config.execution_provider = detector_provider;
                        config.device_id = detector_device_id;
                        candidate = std::make_unique<OnnxPoseEstimator>(config);
                    }
                    if (!worker_state_is_current(filter, frame_generation))
                        continue;
                    pose_estimator = std::move(candidate);
                    pose_signature = requested_pose_signature;
                    if (!pose_model.found) {
                        resolve_pose_model_path(settings, true);
                        blog(LOG_WARNING, "%s",
                             pose_model_missing_log(static_cast<unsigned long long>(frame_generation),
                                                    settings.pose_model_quality)
                                 .c_str());
                    }
                }
                pose_model_loaded = pose_estimator != nullptr && pose_estimator->ready();
                if (!pose_model_loaded) {
                    skip_reason = PoseSkipReason::ModelUnavailable;
                } else {
                    const Rect roi =
                        clamp_rect_to_size({track_box.x - track_box.width * .28f, track_box.y - track_box.height * .25f,
                                            track_box.width * 1.56f, track_box.height * 1.65f},
                                           {static_cast<float>(frame.width), static_cast<float>(frame.height)});
                    const Frame pose_frame = crop_pose_roi(frame, roi, &filter->worker_cancellation);
                    if (current_worker_stopping(filter))
                        continue;
                    if (!roi.valid() || !pose_frame.has_rgba()) {
                        skip_reason = PoseSkipReason::InvalidRoi;
                    } else {
                        const uint64_t pose_start_ns = os_gettime_ns();
                        pose_result = pose_estimator->infer(
                            pose_frame, roi, {static_cast<float>(frame.width), static_cast<float>(frame.height)},
                            frame.timestamp_ns, &filter->worker_cancellation);
                        if (current_worker_stopping(filter))
                            continue;
                        const uint64_t pose_end_ns = os_gettime_ns();
                        pose_ms = static_cast<double>(pose_end_ns - pose_start_ns) / 1000000.0;
                        pose_attempted = true;
                        const PoseAssociation association = associate_pose_to_track(pose_result.people, track_box);
                        if (!publish_worker_state(filter, frame_generation, [&] {
                                pose_timing = filter->pose_timing.record_inference(pose_end_ns, pose_ms);
                                std::lock_guard<std::mutex> tracking_lock(filter->tracking_mutex);
                                if (filter->pose_target_track_id != track_id) {
                                    filter->pose_stabilizer.fallback_now("selected track changed");
                                } else if (association.matched()) {
                                    const PoseFramingAnchor anchor = derive_pose_framing_anchor(
                                        pose_result.people[static_cast<size_t>(association.index)], track_box);
                                    if (!filter->pose_stabilizer.observe_valid(anchor, track_id, track_box,
                                                                               pose_end_ns) &&
                                        filter->pose_stabilizer.runtime().state != PoseFramingState::Acquiring)
                                        skip_reason = PoseSkipReason::AnchorConsistencyRejected;
                                } else {
                                    filter->pose_stabilizer.observe_missing(track_id, pose_end_ns,
                                                                            "pose association failed");
                                    skip_reason = PoseSkipReason::PoseAssociationFailed;
                                }
                            })) {
                            continue;
                        }
                    }
                }
            }
        }
        PoseAnchorRuntime anchor_runtime;
        if (!publish_worker_state(filter, frame_generation, [&] {
                filter->pose_model_available.store(pose_model_loaded, std::memory_order_release);
                {
                    std::lock_guard<std::mutex> tracking_lock(filter->tracking_mutex);
                    anchor_runtime = filter->pose_stabilizer.runtime();
                }
                std::lock_guard<std::mutex> runtime_lock(filter->runtime_mutex);
                filter->runtime.pose_framing_mode = settings.pose_framing_mode;
                filter->runtime.pose_model_path = pose_model.path;
                filter->runtime.pose_model_loaded = pose_model_loaded;
                if (pose_attempted)
                    filter->runtime.last_pose_inference_ms = pose_ms;
                filter->runtime.smoothed_pose_inference_ms = pose_timing.smoothed_inference_ms;
                filter->runtime.pose_configured_interval_ms = settings.pose_interval_ms;
                filter->runtime.pose_effective_interval_ms = schedule.effective_interval_ms;
                filter->runtime.pose_instances = pose_result.people.size();
                filter->runtime.pose_state = pose_framing_state_name(anchor_runtime.state);
                filter->runtime.pose_associated_track_id = anchor_runtime.active_track_id;
                filter->runtime.pose_acquisition_count = anchor_runtime.candidate_valid_results;
                filter->runtime.pose_hold_age_ms =
                    anchor_runtime.hold_start_ns == 0
                        ? 0
                        : static_cast<uint32_t>((schedule.now_ns - anchor_runtime.hold_start_ns) / 1000000ULL);
                filter->runtime.pose_result_age_ms =
                    anchor_runtime.last_valid_pose_ns == 0
                        ? 0.0
                        : static_cast<double>(schedule.now_ns - anchor_runtime.last_valid_pose_ns) / 1000000.0;
                filter->runtime.pose_anchor_method =
                    anchor_runtime.stable_anchor.valid
                        ? pose_anchor_method_to_string(anchor_runtime.stable_anchor.method)
                        : "track box fallback";
                filter->runtime.pose_reason =
                    skip_reason == PoseSkipReason::None
                        ? (anchor_runtime.state == PoseFramingState::Acquiring ? "awaiting second stable result"
                                                                               : anchor_runtime.fallback_reason)
                        : pose_skip_reason_name(skip_reason);
            }))
            continue;
        if (!worker_state_is_current(filter, frame_generation)) {
            filter->detector_available.store(false, std::memory_order_release);
            filter->pose_model_available.store(false, std::memory_order_release);
            if (current_filter_faulted(filter))
                filter->fault_status_pending.store(true, std::memory_order_release);
            continue;
        }
        if (detector_frame_pending) {
            continue;
        }

        const uint64_t now = os_gettime_ns();
        if (worker_state_is_current(filter, frame_generation) &&
            (filter->last_detection_log_ns == 0 || now - filter->last_detection_log_ns >= 2000000000ULL)) {
            const RuntimeInfo runtime = runtime_info_for(filter);
            blog(LOG_INFO,
                 "[obs-auto-framing] completed_generation=%llu detections=%zu inference=%.2f ms model=%s backend=%s "
                 "candidate_floor=%.2f "
                 "effective_interval_ms=%u configured_interval_ms=%u reacquisition_state=%s reacquisition_reason=%s "
                 "inference_avg_ms=%.2f inference_budget_limited=%d low_confidence_candidates=%zu "
                 "low_confidence_matches=%zu occlusion_hold_age_ms=%u reacquisition_success_count=%u "
                 "reacquisition_failure_count=%u",
                 static_cast<unsigned long long>(frame_generation), detection_count, inference_ms,
                 detector_model_quality_to_string(settings.detector_model_quality),
                 detector_backend_to_string(settings.detector_backend), runtime.detector_candidate_floor,
                 runtime.effective_detection_interval_ms, runtime.detection_interval_ms,
                 reacquisition_state_to_string(runtime.reacquisition_state), runtime.reacquisition_reason.c_str(),
                 runtime.smoothed_inference_ms, runtime.inference_budget_limited ? 1 : 0,
                 runtime.tracker_diagnostics.low_confidence_candidates,
                 runtime.tracker_diagnostics.low_confidence_matched_updates,
                 runtime.tracker_diagnostics.occlusion_hold_age_ms, runtime.reacquisition_success_count,
                 runtime.reacquisition_failure_count);
            filter->last_detection_log_ns = now;
        }
    }
}

void detection_worker_loop(AutoFramingFilter* filter) noexcept {
    const WorkerFault fault = contain_worker_operation([filter] { detection_worker_loop_impl(filter); });
    if (worker_fault_is_reportable(fault, current_worker_stopping(filter))) {
        latch_worker_fault(filter, fault);
    }
}

std::vector<PersonTrack> update_selected_tracker(AutoFramingFilter* filter, const AutoFramingSettings& settings,
                                                 const std::vector<Detection>& detections, uint64_t timestamp_ns,
                                                 uint64_t detection_timestamp_ns, const TrackerUpdateOptions& options) {
    if (settings.tracking_algorithm == TrackingAlgorithm::SimpleIou) {
        return filter->iou_tracker.update(detections, timestamp_ns, options);
    }

    ByteTrackConfig config = bytetrack_config_from_settings(settings);
    double result_latency_ms = 0.0;
    if (detection_result_latency_ms(timestamp_ns, detection_timestamp_ns, result_latency_ms)) {
        config.detection_result_latency_ms = static_cast<uint32_t>(result_latency_ms);
    }
    filter->bytetrack_tracker.set_config(config);
    const uint64_t capture_ns = detection_timestamp_ns != 0 ? detection_timestamp_ns : timestamp_ns;
    return filter->bytetrack_tracker.update_at(detections, capture_ns, timestamp_ns, options);
}

std::vector<PersonTrack> predict_selected_tracker(AutoFramingFilter* filter, const AutoFramingSettings& settings,
                                                  uint64_t timestamp_ns, const TrackerUpdateOptions& options) {
    if (settings.tracking_algorithm == TrackingAlgorithm::SimpleIou) {
        return filter->iou_tracker.predict(timestamp_ns, options);
    }

    filter->bytetrack_tracker.set_config(bytetrack_config_from_settings(settings));
    return filter->bytetrack_tracker.predict(timestamp_ns, options);
}

size_t selected_tracker_lost_count(const AutoFramingFilter* filter, TrackingAlgorithm algorithm) {
    return algorithm == TrackingAlgorithm::SimpleIou ? filter->iou_tracker.lost_track_count()
                                                     : filter->bytetrack_tracker.lost_track_count();
}

std::vector<PersonTrack> selected_tracker_debug_tracks(const AutoFramingFilter* filter, TrackingAlgorithm algorithm) {
    return algorithm == TrackingAlgorithm::SimpleIou ? filter->iou_tracker.debug_tracks()
                                                     : filter->bytetrack_tracker.debug_tracks();
}

TrackerDiagnostics selected_tracker_diagnostics(const AutoFramingFilter* filter, TrackingAlgorithm algorithm) {
    if (filter == nullptr || algorithm == TrackingAlgorithm::SimpleIou) {
        return {};
    }
    return filter->bytetrack_tracker.diagnostics();
}

float active_track_confidence_for_runtime(const std::vector<PersonTrack>& tracks) {
    float confidence = 0.0f;
    for (const PersonTrack& track : tracks) {
        confidence = std::max(confidence, track.confidence);
    }
    return confidence;
}

void persist_subject_lock_mode(AutoFramingFilter* filter, SubjectLockMode mode) {
    if (filter == nullptr || filter->source == nullptr) {
        return;
    }

    obs_data_t* source_settings = obs_source_get_settings(filter->source);
    if (source_settings == nullptr) {
        return;
    }

    obs_data_set_string(source_settings, setting_keys::subject_lock_mode, subject_lock_mode_to_string(mode));
    obs_source_update(filter->source, source_settings);
    obs_data_release(source_settings);
}

bool lock_current_subject_clicked_impl(obs_properties_t* props, obs_property_t*, void* data) {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    if (filter == nullptr) {
        return true;
    }

    AutoFramingSettings settings;
    bool switched_to_manual = false;
    {
        std::lock_guard<std::mutex> settings_lock(filter->settings_mutex);
        if (filter->settings.subject_lock_mode == SubjectLockMode::Off) {
            filter->settings.subject_lock_mode = SubjectLockMode::Manual;
            switched_to_manual = true;
        }
        settings = filter->settings;
    }

    if (switched_to_manual) {
        persist_subject_lock_mode(filter, SubjectLockMode::Manual);
    }

    std::vector<int> locked_ids;
    {
        std::lock_guard<std::mutex> tracking_lock(filter->tracking_mutex);
        locked_ids = lock_ids_for_tracks(filter->tracks, settings.tracking_mode);
        reset_subject_lock(filter->subject_lock, locked_ids);
        ++filter->lock_external_change_count;
    }

    blog(LOG_INFO, "[obs-auto-framing] subject lock requested; mode=%s ids=%s",
         subject_lock_mode_to_string(settings.subject_lock_mode), format_track_ids(locked_ids).c_str());
    set_runtime_subject_lock_state(filter, settings.subject_lock_mode, locked_ids, false, 0);
    apply_runtime_status_text(props, runtime_info_for(filter));
    return true;
}

bool lock_current_subject_clicked(obs_properties_t* props, obs_property_t* property, void* data) noexcept {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    if (current_filter_faulted(filter)) {
        reassert_filter_fault_status(filter);
        return false;
    }

    const bool result =
        contain_callback_value<bool>([&] { return lock_current_subject_clicked_impl(props, property, data); }, false,
                                     [filter](CallbackExceptionClass exception) noexcept {
                                         latch_callback_fault(filter, CallbackBoundary::LockCurrentSubject, exception);
                                     });
    if (current_filter_faulted(filter)) {
        log_filter_fault_once(filter);
    }
    return result;
}

bool unlock_subject_clicked_impl(obs_properties_t* props, obs_property_t*, void* data) {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    if (filter == nullptr) {
        return true;
    }

    AutoFramingSettings settings;
    {
        std::lock_guard<std::mutex> settings_lock(filter->settings_mutex);
        settings = filter->settings;
    }

    {
        std::lock_guard<std::mutex> tracking_lock(filter->tracking_mutex);
        reset_subject_lock(filter->subject_lock, {},
                           settings.subject_lock_mode == SubjectLockMode::AutoLockFirstSubject);
        ++filter->lock_external_change_count;
    }

    blog(LOG_INFO, "[obs-auto-framing] subject lock cleared");
    set_runtime_subject_lock_state(filter, settings.subject_lock_mode, {}, false, 0);
    apply_runtime_status_text(props, runtime_info_for(filter));
    return true;
}

bool unlock_subject_clicked(obs_properties_t* props, obs_property_t* property, void* data) noexcept {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    if (current_filter_faulted(filter)) {
        reassert_filter_fault_status(filter);
        return false;
    }

    const bool result =
        contain_callback_value<bool>([&] { return unlock_subject_clicked_impl(props, property, data); }, false,
                                     [filter](CallbackExceptionClass exception) noexcept {
                                         latch_callback_fault(filter, CallbackBoundary::UnlockSubject, exception);
                                     });
    if (current_filter_faulted(filter)) {
        log_filter_fault_once(filter);
    }
    return result;
}

std::string source_frame_linesizes_to_string(const obs_source_frame* frame) {
    if (frame == nullptr) {
        return "n/a";
    }

    char buffer[128] = {};
    std::snprintf(buffer, sizeof(buffer), "[%u, %u, %u, %u]", frame->linesize[0], frame->linesize[1],
                  frame->linesize[2], frame->linesize[3]);
    return buffer;
}

std::string unsupported_source_frame_detail(enum video_format format) {
    std::string detail = "Unsupported source frame format: ";
    detail += get_video_format_name(format);
    detail += ". Try NV12, YUY2, I420, I422, I444, AYUV, I010, P010, or BGRA. ";
    detail += "Model initialization is blocked because no supported frame was captured.";
    return detail;
}

SourceFrameFormat source_frame_format(enum video_format format) {
    switch (format) {
    case VIDEO_FORMAT_RGBA:
        return SourceFrameFormat::Rgba;
    case VIDEO_FORMAT_BGRA:
        return SourceFrameFormat::Bgra;
    case VIDEO_FORMAT_BGRX:
        return SourceFrameFormat::Bgrx;
    case VIDEO_FORMAT_BGR3:
        return SourceFrameFormat::Bgr3;
    case VIDEO_FORMAT_Y800:
        return SourceFrameFormat::Y800;
    case VIDEO_FORMAT_NV12:
        return SourceFrameFormat::Nv12;
    case VIDEO_FORMAT_I420:
        return SourceFrameFormat::I420;
    case VIDEO_FORMAT_I422:
        return SourceFrameFormat::I422;
    case VIDEO_FORMAT_I444:
        return SourceFrameFormat::I444;
    case VIDEO_FORMAT_AYUV:
        return SourceFrameFormat::Ayuv;
    case VIDEO_FORMAT_I010:
        return SourceFrameFormat::I010;
    case VIDEO_FORMAT_P010:
        return SourceFrameFormat::P010;
    case VIDEO_FORMAT_YUY2:
        return SourceFrameFormat::Yuy2;
    case VIDEO_FORMAT_UYVY:
        return SourceFrameFormat::Uyvy;
    case VIDEO_FORMAT_YVYU:
        return SourceFrameFormat::Yvyu;
    default:
        return SourceFrameFormat::Unsupported;
    }
}

std::string invalid_source_frame_layout_detail(enum video_format format,
                                               const SourceFrameLayoutValidation& validation) {
    std::string detail;
    switch (validation.error) {
    case SourceFrameLayoutError::UnsupportedFormat:
        return unsupported_source_frame_detail(format);
    case SourceFrameLayoutError::NullLayout:
        detail = "Source frame layout is unavailable.";
        break;
    case SourceFrameLayoutError::InvalidDimensions:
        detail = "Invalid source frame dimensions.";
        break;
    case SourceFrameLayoutError::MissingPlane:
        detail = "Source frame is missing required plane " + std::to_string(validation.plane) + ".";
        break;
    case SourceFrameLayoutError::InsufficientLineSize:
        detail = "Source frame plane " + std::to_string(validation.plane) + " line size " +
                 std::to_string(validation.actual_linesize) + " is smaller than required " +
                 std::to_string(validation.required_linesize) + ".";
        break;
    case SourceFrameLayoutError::ArithmeticOverflow:
        detail = "Source frame layout arithmetic overflowed.";
        break;
    case SourceFrameLayoutError::None:
        detail = "Source frame layout could not be captured.";
        break;
    }
    return detail + " Model initialization is blocked because no supported frame was captured.";
}

bool copy_source_frame_to_snapshot(const struct obs_source_frame* source_frame, SourceFrameSnapshot& snapshot,
                                   SourceFrameLayoutValidation* validation = nullptr) {
    if (source_frame == nullptr) {
        if (validation != nullptr) {
            *validation = {SourceFrameLayoutError::NullLayout};
        }
        return false;
    }

    SourceFrameLayout layout;
    layout.format = source_frame_format(source_frame->format);
    layout.width = source_frame->width;
    layout.height = source_frame->height;
    layout.timestamp_ns = source_frame->timestamp != 0 ? source_frame->timestamp : os_gettime_ns();
    for (size_t plane = 0; plane < layout.data.size(); ++plane) {
        layout.data[plane] = source_frame->data[plane];
        layout.linesize[plane] = source_frame->linesize[plane];
    }
    return copy_source_frame_layout_to_snapshot(layout, snapshot, validation);
}
obs_source_t* target_for(AutoFramingFilter* filter) {
    return filter != nullptr && filter->source != nullptr ? obs_filter_get_target(filter->source) : nullptr;
}

uint32_t target_width(AutoFramingFilter* filter) {
    obs_source_t* target = target_for(filter);
    if (target == nullptr) {
        return 0;
    }

    uint32_t width = obs_source_get_base_width(target);
    if (width == 0) {
        width = obs_source_get_width(target);
    }
    return width;
}

uint32_t target_height(AutoFramingFilter* filter) {
    obs_source_t* target = target_for(filter);
    if (target == nullptr) {
        return 0;
    }

    uint32_t height = obs_source_get_base_height(target);
    if (height == 0) {
        height = obs_source_get_height(target);
    }
    return height;
}

const char* auto_framing_get_name_impl(void*) { return text("AutoFramingFilter"); }

const char* auto_framing_get_name(void* data) noexcept {
    return contain_callback_value<const char*>([&] { return auto_framing_get_name_impl(data); }, "Auto Framing",
                                               [](CallbackExceptionClass) noexcept {});
}

void auto_framing_defaults_impl(obs_data_t* data) {
    const char* default_user_preset_id = default_user_preset_id_for_build();
    const AutoFramingSettings settings = apply_user_preset_to_settings(
        default_settings(), user_preset_for_id(default_user_preset_id, plugin_is_private_dev_lab_build()));
    obs_data_set_default_bool(data, setting_keys::auto_framing_enabled, settings.auto_framing_enabled);
    obs_data_set_default_string(data, setting_keys::user_preset, default_user_preset_id);
    obs_data_set_default_double(data, setting_keys::tracking_speed, settings.tracking_speed);
    obs_data_set_default_string(data, setting_keys::tracking_algorithm,
                                tracking_algorithm_to_string(settings.tracking_algorithm));
    obs_data_set_default_string(data, setting_keys::tracking_sensitivity,
                                tracking_sensitivity_to_string(settings.tracking_sensitivity));
    obs_data_set_default_double(data, setting_keys::min_zoom, settings.min_zoom);
    obs_data_set_default_double(data, setting_keys::max_zoom, settings.max_zoom);
    obs_data_set_default_string(data, setting_keys::framing_preset, framing_preset_to_string(settings.framing_preset));
    obs_data_set_default_string(data, setting_keys::tracking_mode, tracking_mode_to_string(settings.tracking_mode));
    obs_data_set_default_int(data, setting_keys::detection_interval_ms, settings.detection_interval_ms);
    obs_data_set_default_double(data, setting_keys::dead_zone, settings.dead_zone);
    obs_data_set_default_bool(data, setting_keys::debug_overlay, settings.debug_overlay);
    obs_data_set_default_bool(data, setting_keys::use_mock_detector, settings.use_mock_detector);
    obs_data_set_default_string(data, setting_keys::detector_backend,
                                detector_backend_to_string(settings.detector_backend));
    obs_data_set_default_string(data, setting_keys::model_family, model_family_to_string(settings.model_family));
    obs_data_set_default_string(data, setting_keys::detector_model_quality,
                                detector_model_quality_to_string(settings.detector_model_quality));
    obs_data_set_default_string(data, setting_keys::model_path, "");
    obs_data_set_default_string(data, setting_keys::pose_framing_mode,
                                pose_framing_mode_to_string(settings.pose_framing_mode));
    obs_data_set_default_string(data, setting_keys::pose_model_quality,
                                pose_model_quality_to_string(settings.pose_model_quality));
    obs_data_set_default_string(data, setting_keys::pose_model_path, "");
    obs_data_set_default_int(data, setting_keys::pose_interval_ms, settings.pose_interval_ms);
    obs_data_set_default_double(data, setting_keys::detection_confidence, settings.detection_confidence);
    obs_data_set_default_double(data, setting_keys::detector_score_floor, settings.detector_score_floor);
    obs_data_set_default_double(data, setting_keys::nms_threshold, settings.nms_threshold);
    obs_data_set_default_double(data, setting_keys::bytetrack_track_high_thresh, settings.bytetrack_track_high_thresh);
    obs_data_set_default_double(data, setting_keys::bytetrack_track_low_thresh, settings.bytetrack_track_low_thresh);
    obs_data_set_default_double(data, setting_keys::bytetrack_new_track_thresh, settings.bytetrack_new_track_thresh);
    obs_data_set_default_double(data, setting_keys::bytetrack_match_thresh, settings.bytetrack_match_thresh);
    obs_data_set_default_int(data, setting_keys::bytetrack_track_buffer_frames, settings.bytetrack_track_buffer_frames);
    obs_data_set_default_string(data, setting_keys::subject_lock_mode,
                                subject_lock_mode_to_string(subject_lock_mode_for_new_filters));
}

void auto_framing_defaults(obs_data_t* data) noexcept {
    contain_callback_void([&] { auto_framing_defaults_impl(data); }, [](CallbackExceptionClass) noexcept {});
}

obs_properties_t* auto_framing_properties_impl(void* data) {
    obs_properties_t* props = obs_properties_create();
    if (props == nullptr) {
        throw std::bad_alloc();
    }
    auto props_guard =
        make_callback_resource_guard(props, [](obs_properties_t* owned) noexcept { obs_properties_destroy(owned); });

    const RuntimeInfo runtime = runtime_info_for(data);
    const RuntimeStatusText runtime_text = format_runtime_status_text(runtime);

    obs_properties_add_bool(props, setting_keys::auto_framing_enabled, text("AutoFramingEnabled"));
    obs_properties_add_text(props, "runtime_auto_framing_enabled", runtime_text.auto_framing_enabled.c_str(),
                            OBS_TEXT_INFO);

    obs_property_t* status_prop =
        obs_properties_add_text(props, "runtime_status", runtime_text.status.c_str(), OBS_TEXT_INFO);
    if (runtime.status == RuntimeStatus::Error || runtime.status == RuntimeStatus::DetectorUnavailable ||
        runtime.status == RuntimeStatus::ModelMissing) {
        obs_property_text_set_info_type(status_prop, OBS_TEXT_INFO_ERROR);
    } else if (runtime.status == RuntimeStatus::NoFrameYet || runtime.status == RuntimeStatus::Starting) {
        obs_property_text_set_info_type(status_prop, OBS_TEXT_INFO_WARNING);
    }
    obs_property_text_set_info_word_wrap(status_prop, true);

    const auto* filter = static_cast<const AutoFramingFilter*>(data);
    const FramingState operator_state = filter ? filter->framing_control.state() : FramingState::Tracking;
    const FrameSizeMismatch frame_size_mismatch =
        filter ? filter->frame_size_guard_mismatch.load(std::memory_order_relaxed) : FrameSizeMismatch::None;
    obs_property_t* framing_status = obs_properties_add_text(
        props, framing_status_property, text(framing_status_key(operator_state, frame_size_mismatch)), OBS_TEXT_INFO);
    obs_property_text_set_info_word_wrap(framing_status, true);
    obs_properties_add_text(props, "runtime_backend", runtime_text.processing.c_str(), OBS_TEXT_INFO);
    obs_properties_add_text(props, "runtime_model_family", runtime_text.model_family.c_str(), OBS_TEXT_INFO);
    obs_properties_add_text(props, "runtime_model_loaded", runtime_text.model_loaded.c_str(), OBS_TEXT_INFO);
    obs_property_t* runtime_performance =
        obs_properties_add_text(props, "runtime_performance", runtime_text.performance.c_str(), OBS_TEXT_INFO);
    obs_property_text_set_info_word_wrap(runtime_performance, true);
    obs_property_text_set_info_type(runtime_performance, runtime_text.performance == "Performance: OK"
                                                             ? OBS_TEXT_INFO_NORMAL
                                                             : OBS_TEXT_INFO_WARNING);

    obs_property_t* user_preset = obs_properties_add_list(props, setting_keys::user_preset, text("UserPreset"),
                                                          OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    const bool private_lab = plugin_is_private_dev_lab_build();
    if (private_lab) {
        obs_property_list_add_string(user_preset, text("UserPreset.PresenterYolo26sLab"),
                                     private_lab_default_user_preset_id);
        obs_property_list_add_string(user_preset, text("UserPreset.PresenterYolo26mAccuracyLab"),
                                     "presenter_yolo26m_accuracy_lab");
        obs_property_list_add_string(user_preset, "Presenter Pose Lab", "presenter_pose_lab");
    }
    obs_property_list_add_string(user_preset, text("UserPreset.PresenterSmooth"), "presenter_smooth");
    obs_property_list_add_string(user_preset, text("UserPreset.PresenterFast"), "presenter_fast");
    obs_property_list_add_string(user_preset, text("UserPreset.Group"), "group");
    obs_property_list_add_string(user_preset, text("UserPreset.AccurateSlower"), "accurate_slower");
    obs_property_list_add_string(user_preset, text("UserPreset.LowCpu"), "low_cpu");
    obs_property_set_modified_callback2(user_preset, user_preset_modified, data);

    obs_property_t* processing = obs_properties_add_list(props, setting_keys::detector_backend, text("Processing"),
                                                         OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    for (const auto& choice : processing_choices(private_lab, directml_available_for_processing)) {
        const char* label = text(choice.locale_key);
        const size_t index = obs_property_list_add_string(
            processing, std::strcmp(label, choice.locale_key) == 0 ? choice.label : label, choice.value);
        if (!choice.enabled)
            obs_property_list_item_disable(processing, index, true);
    }

    const auto pause = framing_button_action(FramingButton::Pause, operator_state);
    const auto wide = framing_button_action(FramingButton::Wide, operator_state);
    obs_properties_add_button2(props, pause.name, text(pause.label_key), framing_button_clicked<FramingButton::Pause>,
                               data);
    obs_properties_add_button2(props, wide.name, text(wide.label_key), framing_button_clicked<FramingButton::Wide>,
                               data);

    if (private_lab) {
        obs_property_t* model_family = obs_properties_add_list(props, setting_keys::model_family, text("ModelFamily"),
                                                               OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
        obs_property_list_add_string(model_family, text("ModelFamily.YoloX"), "yolox");
        obs_property_list_add_string(model_family, text("ModelFamily.YoloExperimental"), "yolo_experimental");
        obs_property_set_modified_callback2(model_family, model_family_modified, data);
    }

    obs_property_t* model_quality =
        obs_properties_add_list(props, setting_keys::detector_model_quality, text("DetectionModel"),
                                OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    populate_detection_model_list(model_quality, private_lab ? runtime.model_family : ModelFamily::YoloX);

    if (private_lab) {
        obs_property_t* yolo_warning = obs_properties_add_text(
            props, "yolo_experimental_warning",
            "YOLO26 models are experimental/private-lab only. YOLOX remains the public default.", OBS_TEXT_INFO);
        obs_property_text_set_info_word_wrap(yolo_warning, true);
        obs_property_text_set_info_type(yolo_warning, OBS_TEXT_INFO_WARNING);
        obs_property_set_visible(yolo_warning, runtime.model_family == ModelFamily::YoloExperimental);
    }

    obs_property_t* mode = obs_properties_add_list(props, setting_keys::tracking_mode, text("TrackingMode"),
                                                   OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    obs_property_list_add_string(mode, text("TrackingMode.Presenter"), "presenter");
    obs_property_list_add_string(mode, text("TrackingMode.Group"), "group");

    obs_property_t* preset = obs_properties_add_list(props, setting_keys::framing_preset, text("FramingPreset"),
                                                     OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    obs_property_list_add_string(preset, text("FramingPreset.Balanced"), "balanced");
    obs_property_list_add_string(preset, text("FramingPreset.Tight"), "tight");
    obs_property_list_add_string(preset, text("FramingPreset.Headroom"), "headroom");
    obs_property_list_add_string(preset, text("FramingPreset.FullBody"), "full_body");

    obs_properties_add_float_slider(props, setting_keys::tracking_speed, text("TrackingSpeed"), 0.01, 1.0, 0.01);
    obs_properties_add_float_slider(props, setting_keys::min_zoom, text("MinZoom"), 1.0, 8.0, 0.1);
    obs_properties_add_float_slider(props, setting_keys::max_zoom, text("MaxZoom"), 1.0, 8.0, 0.1);

    if (private_lab) {
        obs_property_t* pose_mode = obs_properties_add_list(
            props, setting_keys::pose_framing_mode, "Pose-Aware Framing", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
        obs_property_list_add_string(pose_mode, "Off", "off");
        obs_property_list_add_string(pose_mode, "Auto (Experimental)", "auto");
        obs_property_t* pose_model = obs_properties_add_list(props, setting_keys::pose_model_quality, "Pose Model",
                                                             OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
        obs_property_list_add_string(pose_model, "YOLO26n Pose Experimental", "yolo26n_pose_experimental");
        obs_property_list_add_string(pose_model, "Custom Pose ONNX", "custom_pose_onnx");
        obs_property_t* pose_warning = obs_properties_add_text(
            props, "pose_framing_warning",
            "Pose-aware framing is experimental/private-lab only. Detection and ByteTrack remain "
            "responsible for subject tracking.",
            OBS_TEXT_INFO);
        obs_property_text_set_info_word_wrap(pose_warning, true);
        obs_property_text_set_info_type(pose_warning, OBS_TEXT_INFO_WARNING);
    }

    obs_property_t* subject_lock_mode = obs_properties_add_list(
        props, setting_keys::subject_lock_mode, text("SubjectLockMode"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    obs_property_list_add_string(subject_lock_mode, text("SubjectLockMode.Off"), "off");
    obs_property_list_add_string(subject_lock_mode, text("SubjectLockMode.AutoLockFirstSubject"),
                                 "auto_lock_first_subject");
    obs_property_list_add_string(subject_lock_mode, text("SubjectLockMode.Manual"), "manual");
    obs_properties_add_button2(props, "lock_current_subject", text("LockCurrentSubject"), lock_current_subject_clicked,
                               data);
    obs_properties_add_button2(props, "unlock_subject", text("UnlockSubject"), unlock_subject_clicked, data);

    obs_properties_add_bool(props, setting_keys::debug_overlay, text("DebugOverlay"));

    obs_properties_t* runtime_stats = obs_properties_create();
    if (runtime_stats == nullptr) {
        throw std::bad_alloc();
    }
    auto runtime_stats_guard = make_callback_resource_guard(
        runtime_stats, [](obs_properties_t* owned) noexcept { obs_properties_destroy(owned); });
    if (obs_properties_add_group(props, "runtime_statistics", text("RuntimeStatistics"), OBS_GROUP_NORMAL,
                                 runtime_stats) == nullptr) {
        throw std::bad_alloc();
    }
    runtime_stats_guard.release();
    obs_properties_add_button2(runtime_stats, "runtime_refresh", text("RefreshRuntimeStatus"),
                               refresh_runtime_status_clicked, data);
    obs_properties_add_text(runtime_stats, "runtime_plugin_version", runtime_text.plugin_version.c_str(),
                            OBS_TEXT_INFO);
    obs_properties_add_text(runtime_stats, "runtime_provider", runtime_text.provider.c_str(), OBS_TEXT_INFO);
    obs_properties_add_text(runtime_stats, "runtime_model_family_details", runtime_text.model_family.c_str(),
                            OBS_TEXT_INFO);
    obs_properties_add_text(runtime_stats, "runtime_model_quality", runtime_text.model_quality.c_str(), OBS_TEXT_INFO);
    if (private_lab) {
        obs_properties_add_text(runtime_stats, "runtime_yolo26_model", runtime_text.yolo26_model.c_str(),
                                OBS_TEXT_INFO);
        obs_property_text_set_info_word_wrap(
            obs_properties_add_text(runtime_stats, "runtime_pose", runtime_text.pose.c_str(), OBS_TEXT_INFO), true);
    }
    obs_property_text_set_info_word_wrap(
        obs_properties_add_text(runtime_stats, "runtime_model_path", runtime_text.model_path.c_str(), OBS_TEXT_INFO),
        true);
    obs_properties_add_text(runtime_stats, "runtime_tracker", runtime_text.tracker.c_str(), OBS_TEXT_INFO);
    obs_property_text_set_info_word_wrap(obs_properties_add_text(runtime_stats, "runtime_subject_lock",
                                                                 runtime_text.subject_lock.c_str(), OBS_TEXT_INFO),
                                         true);
    obs_properties_add_text(runtime_stats, "runtime_inference", runtime_text.inference.c_str(), OBS_TEXT_INFO);
    obs_properties_add_text(runtime_stats, "runtime_capture", runtime_text.capture.c_str(), OBS_TEXT_INFO);
    obs_properties_add_text(runtime_stats, "runtime_detection_submit", runtime_text.detection_submit.c_str(),
                            OBS_TEXT_INFO);
    obs_properties_add_text(runtime_stats, "runtime_detections", runtime_text.detections.c_str(), OBS_TEXT_INFO);
    obs_properties_add_text(runtime_stats, "runtime_detection_age", runtime_text.detection_age.c_str(), OBS_TEXT_INFO);
    obs_properties_add_text(runtime_stats, "runtime_tracker_state", runtime_text.tracker_state.c_str(), OBS_TEXT_INFO);
    obs_properties_add_text(runtime_stats, "runtime_tracks", runtime_text.tracks.c_str(), OBS_TEXT_INFO);
    obs_property_text_set_info_word_wrap(obs_properties_add_text(runtime_stats, "runtime_tracker_stability",
                                                                 runtime_text.tracker_stability.c_str(), OBS_TEXT_INFO),
                                         true);
    obs_property_text_set_info_word_wrap(obs_properties_add_text(runtime_stats, "runtime_reacquisition",
                                                                 runtime_text.reacquisition.c_str(), OBS_TEXT_INFO),
                                         true);
    obs_property_text_set_info_word_wrap(
        obs_properties_add_text(runtime_stats, "runtime_intervals", runtime_text.intervals.c_str(), OBS_TEXT_INFO),
        true);
    obs_property_text_set_info_word_wrap(obs_properties_add_text(runtime_stats, "runtime_confidence_pipeline",
                                                                 runtime_text.confidence_pipeline.c_str(),
                                                                 OBS_TEXT_INFO),
                                         true);
    obs_properties_add_text(runtime_stats, "runtime_crop", runtime_text.crop.c_str(), OBS_TEXT_INFO);

    obs_properties_t* advanced = obs_properties_create();
    if (advanced == nullptr) {
        throw std::bad_alloc();
    }
    auto advanced_guard =
        make_callback_resource_guard(advanced, [](obs_properties_t* owned) noexcept { obs_properties_destroy(owned); });
    if (obs_properties_add_group(props, "advanced_settings", text("AdvancedSettings"), OBS_GROUP_NORMAL, advanced) ==
        nullptr) {
        throw std::bad_alloc();
    }
    advanced_guard.release();

    obs_properties_add_path(advanced, setting_keys::model_path, text("ModelPath"), OBS_PATH_FILE, "ONNX Model (*.onnx)",
                            nullptr);
    if (private_lab) {
        obs_properties_add_path(advanced, setting_keys::pose_model_path, "Custom Pose Model Path", OBS_PATH_FILE,
                                "ONNX Pose Model (*.onnx)", nullptr);
    }

    obs_property_t* algorithm =
        obs_properties_add_list(advanced, setting_keys::tracking_algorithm, text("TrackingAlgorithm"),
                                OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    obs_property_list_add_string(algorithm, text("TrackingAlgorithm.SimpleIou"), "simple_iou");
    obs_property_list_add_string(algorithm, text("TrackingAlgorithm.ByteTrack"), "bytetrack");

    obs_property_t* sensitivity =
        obs_properties_add_list(advanced, setting_keys::tracking_sensitivity, text("TrackingSensitivity"),
                                OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    obs_property_list_add_string(sensitivity, text("TrackingSensitivity.Conservative"), "conservative");
    obs_property_list_add_string(sensitivity, text("TrackingSensitivity.Balanced"), "balanced");
    obs_property_list_add_string(sensitivity, text("TrackingSensitivity.Persistent"), "persistent");

    obs_properties_add_int_slider(advanced, setting_keys::detection_interval_ms, text("DetectionInterval"), 16, 2000,
                                  1);
    if (private_lab) {
        obs_properties_add_int_slider(advanced, setting_keys::pose_interval_ms, "Pose Interval (ms)", 100, 2000, 1);
    }
    obs_properties_add_float_slider(advanced, setting_keys::dead_zone, text("DeadZone"), 0.0, 0.45, 0.01);
    obs_properties_add_float_slider(advanced, setting_keys::detection_confidence, text("DetectionConfidence"), 0.01,
                                    0.99, 0.01);
    obs_properties_add_float_slider(advanced, setting_keys::detector_score_floor, text("DetectorScoreFloor"), 0.01,
                                    0.99, 0.01);
    obs_properties_add_float_slider(advanced, setting_keys::nms_threshold, text("NmsThreshold"), 0.05, 0.95, 0.01);
    obs_properties_add_float_slider(advanced, setting_keys::bytetrack_track_high_thresh,
                                    text("ByteTrackTrackHighThresh"), 0.0, 0.99, 0.01);
    obs_properties_add_float_slider(advanced, setting_keys::bytetrack_track_low_thresh, text("ByteTrackTrackLowThresh"),
                                    0.0, 0.99, 0.01);
    obs_properties_add_float_slider(advanced, setting_keys::bytetrack_new_track_thresh, text("ByteTrackNewTrackThresh"),
                                    0.0, 0.99, 0.01);
    obs_properties_add_float_slider(advanced, setting_keys::bytetrack_match_thresh, text("ByteTrackMatchThresh"), 0.0,
                                    0.99, 0.01);
    obs_properties_add_int_slider(advanced, setting_keys::bytetrack_track_buffer_frames,
                                  text("ByteTrackTrackBufferFrames"), 0, 600, 1);

    return props_guard.release();
}

obs_properties_t* auto_framing_properties(void* data) noexcept {
    return contain_callback_value<obs_properties_t*>([&] { return auto_framing_properties_impl(data); }, nullptr,
                                                     [](CallbackExceptionClass) noexcept {});
}

void* auto_framing_create_impl(obs_data_t* settings, obs_source_t* source) {
    auto filter = std::make_unique<AutoFramingFilter>();
    filter->source = source;
    filter->settings =
        plugin_is_private_dev_lab_build() ? load_settings(settings, true) : load_public_channel_settings(settings);
    filter->framing_control.set_enabled(filter->settings.auto_framing_enabled);
    const char* user_preset = obs_data_get_string(settings, setting_keys::user_preset);
    filter->last_applied_user_preset =
        user_preset != nullptr && user_preset[0] != '\0' ? user_preset : default_user_preset_id_for_build();
    filter->worker_enabled = !env_flag_enabled("OBS_AUTO_FRAMING_DISABLE_WORKER");
    filter->render_enabled = !env_flag_enabled("OBS_AUTO_FRAMING_DISABLE_RENDER");
    const RuntimeObservationConfig observation_config = resolve_runtime_observation_config(
        plugin_is_private_dev_lab_build(), std::getenv("OBS_AUTO_FRAMING_BENCHMARK_OUTPUT_DIR"),
        std::getenv("OBS_AUTO_FRAMING_BENCHMARK_QUEUE_CAPACITY"));
    if (!observation_config.warning.empty())
        blog(LOG_WARNING, "[obs-auto-framing] %s", observation_config.warning.c_str());
    filter->runtime.auto_framing_enabled = filter->settings.auto_framing_enabled;
    filter->runtime.detector_backend = filter->settings.detector_backend;
    filter->runtime.model_family = filter->settings.model_family;
    filter->runtime.detector_model_quality = filter->settings.detector_model_quality;
    filter->runtime.detection_interval_ms = filter->settings.detection_interval_ms;
    filter->runtime.effective_detection_interval_ms = filter->settings.detection_interval_ms;
    filter->runtime.detector_candidate_floor = detector_candidate_floor_for_settings(filter->settings);
    filter->runtime.tracking_algorithm = filter->settings.tracking_algorithm;
    filter->runtime.subject_lock_mode = filter->settings.subject_lock_mode;
    filter->runtime.pose_framing_mode = filter->settings.pose_framing_mode;
    filter->runtime.pose_state = filter->settings.pose_framing_mode == PoseFramingMode::Auto ? "waiting" : "inactive";
    filter->runtime.pose_configured_interval_ms = filter->settings.pose_interval_ms;
    filter->runtime.pose_effective_interval_ms = filter->settings.pose_interval_ms;
    if (filter->settings.auto_framing_enabled) {
        filter->runtime.status = RuntimeStatus::NoFrameYet;
        filter->runtime.status_detail = "Waiting for source video.";
    } else {
        filter->runtime.status = RuntimeStatus::Disabled;
        filter->runtime.status_detail = "Auto framing disabled.";
    }
    blog(
        LOG_INFO,
        "[obs-auto-framing] filter created; backend=%s model_family=%s model_variant=%s tracker=%s render=%s worker=%s",
        detector_backend_to_string(filter->settings.detector_backend),
        model_family_to_string(filter->settings.model_family),
        detector_model_quality_to_string(filter->settings.detector_model_quality),
        tracking_algorithm_to_string(filter->settings.tracking_algorithm),
        filter->render_enabled ? "enabled" : "disabled", filter->worker_enabled ? "enabled" : "disabled");

    if (filter->render_enabled && !filter->renderer.initialize()) {
        blog(LOG_ERROR, "[obs-auto-framing] crop renderer initialization failed; filter will pass video through");
        filter->render_enabled = false;
        if (filter->settings.auto_framing_enabled) {
            set_runtime_status(filter.get(), RuntimeStatus::Error, "Crop renderer unavailable.");
        }
    }

    // Start owned threads only after all ordinary allocating filter initialization is complete.
    if (observation_config.enabled) {
        std::string observation_warning;
        filter->runtime_observation =
            create_runtime_observation(observation_config, observation_warning, [](const std::string& detail) {
                blog(LOG_WARNING, "[obs-auto-framing] %s", detail.c_str());
            });
        if (!observation_warning.empty())
            blog(LOG_WARNING, "[obs-auto-framing] %s", observation_warning.c_str());
        if (filter->runtime_observation != nullptr) {
            blog(LOG_INFO, "[obs-auto-framing] runtime observation enabled; session=%s queue_capacity=%zu drop=new",
                 filter->runtime_observation->session_id().c_str(), observation_config.queue_capacity);
        }
    }

    if (filter->worker_enabled) {
        const WorkerFault startup_fault = contain_worker_operation([&filter] {
            filter->detection_thread =
                detection_worker_thread_pool().start([state = filter.get()] { detection_worker_loop(state); });
        });
        if (worker_faulted(startup_fault)) {
            latch_worker_fault(filter.get(), thread_start_fault(startup_fault));
        }
    } else {
        blog(LOG_WARNING, "[obs-auto-framing] detection worker disabled by OBS_AUTO_FRAMING_DISABLE_WORKER");
    }
    filter->pause_hotkeys = register_framing_hotkey_pair<FramingCommand::Pause, FramingCommand::Resume>(filter.get());
    filter->wide_hotkeys = register_framing_hotkey_pair<FramingCommand::Wide, FramingCommand::Presenter>(filter.get());
    return filter.release();
}

void* auto_framing_create(obs_data_t* settings, obs_source_t* source) noexcept {
    return contain_callback_value<void*>(
        [&] { return auto_framing_create_impl(settings, source); }, nullptr,
        [](CallbackExceptionClass exception) noexcept {
            try {
                blog(LOG_ERROR, "[obs-auto-framing] filter creation failed after %s; no filter was created.",
                     callback_exception_name(exception));
            } catch (...) {
            }
        });
}

void auto_framing_load_impl(void* data, obs_data_t* settings) {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    if (filter == nullptr || settings == nullptr) {
        return;
    }
    const bool keep_off =
        loaded_filter_keeps_lock_off(obs_data_has_user_value(settings, setting_keys::subject_lock_default_revision),
                                     obs_data_has_user_value(settings, setting_keys::subject_lock_mode));
    obs_data_set_int(settings, setting_keys::subject_lock_default_revision, current_subject_lock_default_revision);
    if (keep_off) {
        blog(LOG_INFO, "[obs-auto-framing] Subject Lock stays Off for a filter saved before Lock Current Person "
                       "became the default");
        persist_subject_lock_mode(filter, SubjectLockMode::Off);
    }
}

void auto_framing_load(void* data, obs_data_t* settings) noexcept {
    contain_callback_void([&] { auto_framing_load_impl(data, settings); },
                          [](CallbackExceptionClass exception) noexcept {
                              try {
                                  blog(LOG_ERROR, "[obs-auto-framing] loading filter settings failed after %s.",
                                       callback_exception_name(exception));
                              } catch (...) {
                              }
                          });
}

void auto_framing_save_impl(obs_data_t* settings) {
    if (settings != nullptr) {
        obs_data_set_int(settings, setting_keys::subject_lock_default_revision, current_subject_lock_default_revision);
    }
}

void auto_framing_save(void*, obs_data_t* settings) noexcept {
    contain_callback_void([&] { auto_framing_save_impl(settings); }, [](CallbackExceptionClass) noexcept {});
}

void stop_and_join_detection_worker(AutoFramingFilter* filter) {
    if (filter == nullptr)
        return;

    // Terminal stop is monotonic and independent from settings-reset generations. Marking it first rejects new
    // capture/submission and prevents a new active-run registration while shutdown clears callback-owned state.
    filter->worker_cancellation.mark_stopping();
    {
        // An update/tick that started before the stop marker finishes before state is cleared. A callback waiting on
        // this guard observes the marker and returns before touching state once the guard is released.
        auto transition = filter->settings_transition.acquire();
        filter->publication_gate.invalidate_and_wait();
        filter->detector_worker_busy.store(false, std::memory_order_release);
        filter->detector_available.store(false, std::memory_order_release);
        filter->pose_model_available.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(filter->worker_mutex);
            filter->pending_frame = {};
            filter->pending_settings = {};
            filter->pending_frame_available = false;
            filter->pending_generation = 0;
            filter->session_coordinator.take();
        }
        {
            std::lock_guard<std::mutex> lock(filter->detection_result_mutex);
            filter->latest_detections.clear();
            filter->latest_detection_frame_width = 0;
            filter->latest_detection_frame_height = 0;
            filter->latest_detection_timestamp_ns = 0;
            filter->latest_detection_generation = 0;
            filter->latest_detection_available = false;
        }
        {
            std::lock_guard<std::mutex> lock(filter->latest_frame_mutex);
            filter->latest_frame = {};
            filter->has_latest_frame = false;
            filter->latest_frame_capture_ns = 0;
        }
        filter->last_submit_ns.store(0, std::memory_order_release);
    }

    filter->worker_cancellation.cancel_active();
    filter->worker_cv.notify_one();

    if (filter->detection_thread.joinable()) {
        filter->detection_thread.join();
    }
    filter->detector_worker_busy.store(false, std::memory_order_release);
}

void auto_framing_destroy_impl(AutoFramingFilter* filter) {
    if (filter == nullptr) {
        return;
    }

    obs_hotkey_pair_unregister(filter->pause_hotkeys);
    obs_hotkey_pair_unregister(filter->wide_hotkeys);
    blog(LOG_INFO, "[obs-auto-framing] filter destroying");
    stop_and_join_detection_worker(filter);

    if (filter->runtime_observation != nullptr)
        filter->runtime_observation->shutdown();

    blog(LOG_INFO, "[obs-auto-framing] filter destroyed");
    delete filter;
}

void auto_framing_destroy(void* data) noexcept {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    if (filter == nullptr) {
        return;
    }

    const CallbackExceptionClass exception = contain_callback_void(
        [&] {
            auto_framing_destroy_impl(filter);
            filter = nullptr;
        },
        [](CallbackExceptionClass) noexcept {});
    if (exception == CallbackExceptionClass::None || filter == nullptr) {
        return;
    }

    bool worker_joined = false;
    try {
        stop_and_join_detection_worker(filter);
        worker_joined = !filter->detection_thread.joinable();
    } catch (...) {
    }
    if (!worker_joined) {
        try {
            blog(LOG_ERROR,
                 "[obs-auto-framing] filter destruction failed after %s; state was retained because its worker "
                 "could not be joined safely.",
                 callback_exception_name(exception));
        } catch (...) {
        }
        return;
    }

    if (filter->runtime_observation != nullptr) {
        try {
            filter->runtime_observation->shutdown();
        } catch (...) {
            // The observer owns its thread and references only itself. Retain it if its join cannot be proven safe.
            filter->runtime_observation.release();
        }
    }
    try {
        blog(LOG_ERROR, "[obs-auto-framing] filter destruction recovered after %s.",
             callback_exception_name(exception));
    } catch (...) {
    }
    delete filter;
}

void auto_framing_update_impl(void* data, obs_data_t* obs_settings) {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    if (filter == nullptr) {
        return;
    }

    if (current_worker_stopping(filter))
        return;

    if (!filter_fault_allows_update(current_worker_fault(filter), current_callback_fault(filter))) {
        // OBS persists obs_settings independently; this unrecoverable instance intentionally ignores reconfiguration.
        reassert_filter_fault_status(filter);
        return;
    }

    std::optional<AutoFramingSettings> public_settings;
    if (!plugin_is_private_dev_lab_build()) {
        public_settings = load_public_channel_settings(obs_settings);
    }

    // Transition -> settings -> narrow callback-owned locks is the callback lock order. The worker never takes the
    // transition guard, so acquiring it cannot wait for inference, session construction, or session destruction.
    auto transition = filter->settings_transition.acquire();
    if (current_worker_stopping(filter))
        return;
    if (!filter_fault_allows_update(current_worker_fault(filter), current_callback_fault(filter))) {
        reassert_filter_fault_status(filter);
        return;
    }

    const AutoFramingSettings updated =
        public_settings ? std::move(*public_settings) : load_settings(obs_settings, true);
    const char* user_preset = obs_data_get_string(obs_settings, setting_keys::user_preset);
    const std::string updated_user_preset = user_preset != nullptr ? user_preset : "";
    AutoFramingSettings previous;
    bool detector_changed = false;
    bool tracking_changed = false;
    bool pose_changed = false;
    bool subject_lock_changed = false;
    bool enabled_changed = false;
    uint64_t reset_generation = 0;
    {
        std::lock_guard<std::mutex> lock(filter->settings_mutex);
        previous = filter->settings;
        detector_changed = detector_settings_changed(previous, updated);
        tracking_changed = tracking_state_settings_changed(previous, updated);
        pose_changed = pose_settings_changed(previous, updated);
        subject_lock_changed = previous.subject_lock_mode != updated.subject_lock_mode;
        enabled_changed = previous.auto_framing_enabled != updated.auto_framing_enabled;
        filter->settings = updated;
        if (enabled_changed)
            filter->framing_control.set_enabled(updated.auto_framing_enabled);
        if (!updated_user_preset.empty())
            filter->last_applied_user_preset = updated_user_preset;
        if (enabled_changed || detector_changed || tracking_changed || pose_changed || subject_lock_changed)
            reset_generation = filter->publication_gate.invalidate_without_wait();
    }

    if (!updated.auto_framing_enabled) {
        if (enabled_changed || detector_changed || tracking_changed || pose_changed || subject_lock_changed) {
            blog(LOG_INFO, "[obs-auto-framing] auto framing disabled; clearing tracker, detections, and crop state");
            reset_tracking_state(filter, updated, reset_generation,
                                 detector_changed
                                     ? WorkerSessionReset::DetectorAndPose
                                     : (pose_changed ? WorkerSessionReset::PoseOnly : WorkerSessionReset::None));
        }
        mark_auto_framing_disabled(filter);
        reassert_filter_fault_status(filter);
        transition.publish_ready(filter->publication_gate.current_generation());
        return;
    }

    if (enabled_changed) {
        blog(LOG_INFO, "[obs-auto-framing] auto framing enabled; resetting tracker and crop state");
        reset_tracking_state(filter, updated, reset_generation,
                             detector_changed
                                 ? WorkerSessionReset::DetectorAndPose
                                 : (pose_changed ? WorkerSessionReset::PoseOnly : WorkerSessionReset::None));
        mark_auto_framing_enabled(filter, "Auto framing enabled; waiting for a new frame.");
    } else if (detector_changed) {
        blog(LOG_INFO,
             "[obs-auto-framing] detector settings changed; resetting detector, tracker, detections, and crop state "
             "(backend=%s model_family=%s model_variant=%s)",
             detector_backend_to_string(updated.detector_backend), model_family_to_string(updated.model_family),
             detector_model_quality_to_string(updated.detector_model_quality));
        reset_tracking_state(filter, updated, reset_generation, WorkerSessionReset::DetectorAndPose);
    } else if (tracking_changed) {
        blog(LOG_INFO, "[obs-auto-framing] tracking/crop settings changed; resetting tracker and crop state");
        reset_tracking_state(filter, updated, reset_generation,
                             pose_changed ? WorkerSessionReset::PoseOnly : WorkerSessionReset::None);
    } else if (pose_changed) {
        reset_pose_state(filter, updated, reset_generation, "pose settings changed", true);
    } else if (subject_lock_changed) {
        {
            std::lock_guard<std::mutex> tracking_lock(filter->tracking_mutex);
            reset_subject_lock(filter->subject_lock);
            ++filter->lock_external_change_count;
        }
        reset_pose_state(filter, updated, reset_generation, "subject lock changed", false);
        set_runtime_subject_lock_state(filter, updated.subject_lock_mode, {}, false, 0);
    }

    // A concurrent worker fault may have followed the entry check and ordinary reset/status writes above.
    reassert_filter_fault_status(filter);
    transition.publish_ready(filter->publication_gate.current_generation());
}

void auto_framing_update(void* data, obs_data_t* obs_settings) noexcept {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    contain_callback_void([&] { auto_framing_update_impl(data, obs_settings); },
                          [filter](CallbackExceptionClass exception) noexcept {
                              latch_callback_fault(filter, CallbackBoundary::Update, exception);
                          });
    if (current_filter_faulted(filter)) {
        log_filter_fault_once(filter);
    }
}

void auto_framing_video_tick_impl(void* data, float seconds, bool& refresh_framing_properties) {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    if (filter == nullptr) {
        return;
    }

    // Keep one coherent settings generation across result consumption, tracker/crop work, and pending-frame install.
    // Updates can wait only for this callback-owned work; the guard is independent of the detection worker.
    auto transition = filter->settings_transition.acquire();
    if (current_worker_stopping(filter))
        return;
    if (current_filter_faulted(filter)) {
        log_filter_fault_once(filter);
        return;
    }

    AutoFramingSettings settings;
    uint64_t settings_generation = 0;
    {
        std::lock_guard<std::mutex> lock(filter->settings_mutex);
        settings = filter->settings;
        settings_generation = filter->publication_gate.current_generation();
    }
    if (!transition.generation_ready(settings_generation))
        return;

    const FramingState operator_state = filter->framing_control.state();
    refresh_framing_properties = operator_state != filter->last_framing_properties_state;
    filter->last_framing_properties_state = operator_state;

    const uint32_t target_frame_width = target_width(filter);
    const uint32_t target_frame_height = target_height(filter);
    uint32_t width = target_frame_width;
    uint32_t height = target_frame_height;
    if (width > 0 && height > 0) {
        filter->source_width.store(width, std::memory_order_relaxed);
        filter->source_height.store(height, std::memory_order_relaxed);
    } else {
        width = filter->source_width.load(std::memory_order_relaxed);
        height = filter->source_height.load(std::memory_order_relaxed);
    }

    if (!settings.auto_framing_enabled) {
        const bool was_active = filter->frame_size_guard.active();
        filter->frame_size_guard.reset();
        if (was_active) {
            filter->frame_size_guard_mismatch.store(FrameSizeMismatch::None, std::memory_order_relaxed);
            refresh_framing_properties = true;
            blog(LOG_INFO, "[obs-auto-framing] filter-order guard cleared because Auto Framing is off.");
        }
        mark_auto_framing_disabled(filter);
        return;
    }

    if (width == 0 || height == 0) {
        {
            std::lock_guard<std::mutex> tracking_lock(filter->tracking_mutex);
            filter->crop_controller.reset(operator_state);
            filter->presenter_motion_estimator.reset();
            filter->presenter_body_estimator.reset();
        }
        publish_ordinary_runtime_status(filter, [&] {
            filter->runtime.operator_state = visible_framing_state(operator_state);
            filter->runtime.status = RuntimeStatus::NoFrameYet;
            filter->runtime.status_detail = "Waiting for source dimensions.";
        });
        return;
    }

    const uint64_t now = os_gettime_ns();
    const bool yolo26m = settings.model_family == ModelFamily::YoloExperimental &&
                         settings.detector_model_quality == DetectorModelQuality::Yolo26mExperimental;
    const ReacquisitionConfig reacquisition_config = reacquisition_config_for(yolo26m, settings.detection_interval_ms);
    ReacquisitionRuntime reacquisition_runtime;
    double smoothed_inference_ms = 0.0;
    {
        std::lock_guard<std::mutex> adaptive_lock(filter->reacquisition_mutex);
        reacquisition_runtime = filter->reacquisition;
        smoothed_inference_ms = filter->smoothed_inference_ms;
    }
    bool inference_budget_limited = false;
    const uint32_t effective_interval_ms = effective_detection_interval_ms(
        reacquisition_config, reacquisition_runtime, smoothed_inference_ms, &inference_budget_limited);
    const bool should_detect =
        detection_interval_elapsed(now, filter->last_submit_ns.load(std::memory_order_relaxed), effective_interval_ms);

    std::vector<Detection> detections_to_track;
    uint32_t detection_frame_width = 0;
    uint32_t detection_frame_height = 0;
    uint64_t detection_timestamp_ns = 0;
    uint64_t detection_generation = 0;
    bool has_detection_update = false;

    {
        std::lock_guard<std::mutex> lock(filter->detection_result_mutex);
        if (filter->latest_detection_available &&
            filter_result_is_accepted(current_worker_fault(filter), current_callback_fault(filter),
                                      filter->latest_detection_generation,
                                      filter->publication_gate.current_generation())) {
            detections_to_track = filter->latest_detections;
            detection_frame_width = filter->latest_detection_frame_width;
            detection_frame_height = filter->latest_detection_frame_height;
            detection_timestamp_ns = filter->latest_detection_timestamp_ns;
            detection_generation = filter->latest_detection_generation;
            filter->latest_detection_available = false;
            has_detection_update = true;
        } else if (filter->latest_detection_available) {
            filter->latest_detection_available = false;
        }
    }

    bool submitted_detection_frame = false;
    if (filter->worker_enabled && !current_filter_faulted(filter) && !current_worker_stopping(filter) &&
        should_detect) {
        if (settings.detector_backend == DetectorBackend::Mock) {
            std::lock_guard<std::mutex> lock(filter->worker_mutex);
            if (transition.generation_ready(settings_generation) &&
                settings_generation == filter->publication_gate.current_generation() &&
                filter->session_coordinator.permits_frame_generation(settings_generation) &&
                filter_accepts_submission(current_worker_fault(filter), current_callback_fault(filter),
                                          current_worker_stopping(filter), filter->pending_frame_available)) {
                filter->pending_frame = source_frame_snapshot_without_planes(width, height, now, now);
                filter->pending_settings = settings;
                filter->pending_generation = settings_generation;
                filter->pending_frame_available = true;
                filter->last_submit_ns.store(now, std::memory_order_relaxed);
                submitted_detection_frame = true;
                filter->worker_cv.notify_one();
            }
        } else if (detector_backend_uses_onnx(settings.detector_backend)) {
            std::lock_guard<std::mutex> frame_lock(filter->latest_frame_mutex);
            const bool waiting_status_due = waiting_for_captured_frame_status_due(
                filter->last_processed_detection_timestamp_ns, filter->latest_source_frame_ns, now,
                stale_detection_age_threshold_ms(effective_interval_ms));
            const uint64_t last_submit_ns = filter->last_submit_ns.load(std::memory_order_relaxed);
            if (filter->has_latest_frame && last_submit_ns != 0 && filter->latest_frame_capture_ns <= last_submit_ns) {
                filter->has_latest_frame = false;
                filter->latest_frame_capture_ns = 0;
            }

            if (filter->has_latest_frame && filter->latest_frame.has_planes()) {
                std::lock_guard<std::mutex> worker_lock(filter->worker_mutex);
                if (transition.generation_ready(settings_generation) &&
                    settings_generation == filter->publication_gate.current_generation() &&
                    filter->session_coordinator.permits_frame_generation(settings_generation) &&
                    filter_accepts_submission(current_worker_fault(filter), current_callback_fault(filter),
                                              current_worker_stopping(filter), filter->pending_frame_available)) {
                    std::swap(filter->pending_frame, filter->latest_frame);
                    filter->pending_settings = settings;
                    filter->pending_generation = settings_generation;
                    filter->pending_frame_available = true;
                    filter->has_latest_frame = false;
                    filter->latest_frame_capture_ns = 0;
                    filter->last_submit_ns.store(now, std::memory_order_relaxed);
                    submitted_detection_frame = true;
                    filter->worker_cv.notify_one();
                }
            } else if (waiting_status_due && filter->detector_available.load(std::memory_order_relaxed)) {
                publish_ordinary_runtime_status(filter, [&] {
                    show_tick_waiting_status(filter->runtime.status, filter->runtime.status_detail,
                                             filter->tick_waiting_status);
                });
            }
        }
    }
    if (submitted_detection_frame) {
        record_submitted_detection_frame(filter, now);
    }

    if (has_detection_update &&
        !filter_result_is_accepted(current_worker_fault(filter), current_callback_fault(filter), detection_generation,
                                   filter->publication_gate.current_generation())) {
        has_detection_update = false;
        detections_to_track.clear();
        detection_timestamp_ns = 0;
    }

    if (has_detection_update) {
        filter->last_processed_detection_timestamp_ns = detection_timestamp_ns != 0 ? detection_timestamp_ns : now;
        record_detection_result_latency(filter, now, detection_timestamp_ns);
    }

    if (filter->tick_waiting_status.shown) {
        uint64_t latest_source_frame_ns;
        {
            std::lock_guard<std::mutex> frame_lock(filter->latest_frame_mutex);
            latest_source_frame_ns = filter->latest_source_frame_ns;
        }
        const bool waiting_status_due =
            waiting_for_captured_frame_status_due(filter->last_processed_detection_timestamp_ns, latest_source_frame_ns,
                                                  now, stale_detection_age_threshold_ms(effective_interval_ms));
        if (!waiting_status_due) {
            publish_ordinary_runtime_status(filter, [&] {
                clear_tick_waiting_status(filter->runtime.status, filter->runtime.status_detail,
                                          filter->tick_waiting_status);
            });
        }
    }

    const uint64_t last_detection_timestamp_ns = filter->last_processed_detection_timestamp_ns;
    double detection_age_ms = 0.0;
    if (last_detection_timestamp_ns != 0 && now > last_detection_timestamp_ns) {
        detection_age_ms = static_cast<double>(now - last_detection_timestamp_ns) / 1000000.0;
    }
    TrackerRuntimeState tracker_runtime_state = TrackerRuntimeState::Predicting;
    if (has_detection_update) {
        tracker_runtime_state = TrackerRuntimeState::Detecting;
    } else if (last_detection_timestamp_ns != 0 &&
               detection_age_ms > stale_detection_age_threshold_ms(settings.detection_interval_ms)) {
        tracker_runtime_state = TrackerRuntimeState::PredictionGuarded;
    }

    Rect crop;
    Rect target_crop;
    CropMotionDiagnostics crop_motion;
    std::vector<PersonTrack> active_tracks;
    std::vector<PersonTrack> debug_tracks;
    size_t lost_track_count = 0;
    TrackerDiagnostics tracker_diagnostics;
    bool locked_subject_missing = false;
    bool framed_low_confidence = false;
    PoseAnchorRuntime pose_anchor_runtime;
    int presenter_track_id = -1;
    Rect presenter_box;
    PresenterState presenter_state;
    RuntimeObservationCropReplay crop_replay;
    RuntimeObservationIdentity identity;
    SubjectLockRelease subject_lock_release;
    SubjectLockAcquisition subject_lock_acquisition;
    bool frame_size_guard_changed = false;
    const ByteTrackConfig lock_tracker_config = bytetrack_config_from_settings(settings);
    const uint32_t auto_release_after_ms = lock_tracker_config.locked_recently_lost_recovery_ms;
    const AutoLockRules auto_lock_rules{true, lock_tracker_config.track_high_thresh,
                                        lock_tracker_config.new_track_thresh};

    {
        std::lock_guard<std::mutex> tracking_lock(filter->tracking_mutex);
        if (filter->pose_source_width != 0 && filter->pose_source_height != 0 &&
            (std::abs(static_cast<float>(width) / static_cast<float>(filter->pose_source_width) - 1.0f) > .15f ||
             std::abs(static_cast<float>(height) / static_cast<float>(filter->pose_source_height) - 1.0f) > .15f)) {
            filter->pose_stabilizer.fallback_now("source dimensions changed");
        }
        filter->pose_source_width = width;
        filter->pose_source_height = height;
        const bool record_identity = filter->runtime_observation != nullptr && filter->runtime_observation->active();
        if (record_identity)
            identity.pre_lock = capture_runtime_observation_lock(filter->subject_lock);
        const TrackerUpdateOptions tracker_options = tracker_options_for_subject_lock(settings, filter->subject_lock);

        if (has_detection_update &&
            !filter_result_is_accepted(current_worker_fault(filter), current_callback_fault(filter),
                                       detection_generation, filter->publication_gate.current_generation())) {
            has_detection_update = false;
            detections_to_track.clear();
            detection_timestamp_ns = 0;
        }

        frame_size_guard_changed =
            filter->frame_size_guard.update(has_detection_update, detection_frame_width, detection_frame_height,
                                            target_frame_width, target_frame_height, now);
        if (has_detection_update) {
            ++filter->tracker_call_sequence;
            filter->tracks = update_selected_tracker(filter, settings, detections_to_track, now, detection_timestamp_ns,
                                                     tracker_options);
            subject_lock_release = reconcile_subject_lock_after_tracker_update(
                settings, detections_to_track, filter->subject_lock, filter->tracks, now, auto_release_after_ms,
                auto_lock_rules, &subject_lock_acquisition);
        } else {
            ++filter->tracker_call_sequence;
            filter->tracks = predict_selected_tracker(filter, settings, now, tracker_options);
            subject_lock_release = reconcile_subject_lock_after_tracker_prediction(
                settings, filter->subject_lock, filter->tracks, now, auto_release_after_ms, auto_lock_rules,
                &subject_lock_acquisition);
        }
        filter->debug_tracks = selected_tracker_debug_tracks(filter, settings.tracking_algorithm);

        const PersonTrack* presenter =
            settings.tracking_mode == TrackingMode::Presenter ? select_presenter_track(filter->tracks) : nullptr;
        filter->pose_target_box = presenter != nullptr ? presenter->box : Rect{};
        filter->pose_target_track_id = presenter != nullptr ? presenter->id : -1;
        presenter_track_id = filter->pose_target_track_id;
        presenter_box = filter->pose_target_box;
        if (record_identity) {
            auto& call = identity.call;
            identity.algorithm = settings.tracking_algorithm;
            call.sequence = filter->tracker_call_sequence;
            call.kind = has_detection_update ? RuntimeObservationCallKind::Update : RuntimeObservationCallKind::Predict;
            call.tracking_mode = settings.tracking_mode;
            call.lock_mode = settings.subject_lock_mode;
            call.reset_count = filter->tracker_reset_count;
            call.lock_external_change_count = filter->lock_external_change_count;
            call.now_ns = now;
            call.capture_ns = has_detection_update ? detection_timestamp_ns : 0;
            call.auto_release_ms = auto_release_after_ms;
            call.config = filter->bytetrack_tracker.config();
            if (has_detection_update)
                call.detections.capture(detections_to_track);
            identity.allow_new_tracks = tracker_options.allow_new_tracks;
            for (int id : tracker_options.locked_track_ids)
                append_runtime_observation_identity_id(identity.option_locked_ids, id);
            identity.tracks.capture(filter->debug_tracks);
            for (const PersonTrack& track : filter->tracks)
                append_runtime_observation_identity_id(identity.returned_ids, track.id);
            identity.lock = capture_runtime_observation_lock(filter->subject_lock);
            identity.released = subject_lock_release.released;
            for (int id : subject_lock_release.released_ids)
                append_runtime_observation_identity_id(identity.released_ids, id);
            identity.release_lost_ms = subject_lock_release.lost_ms;
            identity.diagnostics = selected_tracker_diagnostics(filter, settings.tracking_algorithm);
            identity.presenter_track_id = presenter_track_id;
            identity.previous_call = filter->last_observed_tracker_call;
            filter->last_observed_tracker_call = call;
        }
        const PoseFramingAnchor* pose_anchor =
            presenter != nullptr && settings.pose_framing_mode == PoseFramingMode::Auto
                ? filter->pose_stabilizer.anchor_for_track(presenter->id, now)
                : nullptr;
        if (presenter == nullptr || settings.pose_framing_mode != PoseFramingMode::Auto ||
            settings.tracking_mode != TrackingMode::Presenter) {
            filter->pose_stabilizer.fallback_now(settings.pose_framing_mode == PoseFramingMode::Auto ? "no presenter"
                                                                                                     : "pose disabled");
        }
        pose_anchor_runtime = filter->pose_stabilizer.runtime();

        presenter_state =
            make_presenter_state(filter->tracks, settings.tracking_mode, settings.pose_framing_mode, pose_anchor);
        presenter_state.edges =
            presenter_edges(presenter_state.subject_box, {static_cast<float>(width), static_cast<float>(height)});
        presenter_state.motion =
            filter->presenter_motion_estimator.update(presenter_state, static_cast<double>(seconds));
        presenter_state.body_estimate =
            filter->presenter_body_estimator.update(presenter_state, static_cast<double>(seconds));
        if (filter->frame_size_guard.active() && operator_state == FramingState::Tracking)
            presenter_state = {};
        crop_replay.had_crop = filter->crop_controller.has_crop();
        crop_replay.prev_current = filter->crop_controller.current_crop();
        crop_replay.prev_target = filter->crop_controller.target_crop();
        crop_replay.steady = filter->crop_controller.steady_state();
        crop_replay.tick_seconds = seconds;
        crop_replay.crop_update_sequence = ++filter->crop_update_sequence;
        crop = filter->crop_controller.update({static_cast<float>(width), static_cast<float>(height)}, presenter_state,
                                              settings, static_cast<double>(seconds), operator_state);
        target_crop = filter->crop_controller.target_crop();
        crop_motion = filter->crop_controller.motion_diagnostics();
        active_tracks = filter->tracks;
        debug_tracks = filter->debug_tracks;
        lost_track_count = selected_tracker_lost_count(filter, settings.tracking_algorithm);
        tracker_diagnostics = selected_tracker_diagnostics(filter, settings.tracking_algorithm);
        framed_low_confidence = framed_low_confidence_update(settings.tracking_mode, filter->tracks, presenter_track_id,
                                                             tracker_options.locked_track_ids,
                                                             tracker_diagnostics.low_confidence_matched_updates);
        set_runtime_subject_lock_state(filter, settings.subject_lock_mode, filter->subject_lock.locked_track_ids,
                                       filter->subject_lock.locked_subject_lost,
                                       filter->subject_lock.ignored_detection_count);
        locked_subject_missing = filter->subject_lock.locked_subject_lost;

        filter->crop_x.store(crop.x, std::memory_order_relaxed);
        filter->crop_y.store(crop.y, std::memory_order_relaxed);
        filter->crop_width.store(crop.width, std::memory_order_relaxed);
        filter->crop_height.store(crop.height, std::memory_order_relaxed);
    }

    if (frame_size_guard_changed) {
        const FrameSizeMismatch mismatch = filter->frame_size_guard.mismatch();
        filter->frame_size_guard_mismatch.store(mismatch, std::memory_order_relaxed);
        refresh_framing_properties = true;
        switch (mismatch) {
        case FrameSizeMismatch::None:
            blog(LOG_INFO, "[obs-auto-framing] captured frames match the filter output again.");
            break;
        case FrameSizeMismatch::Size:
            blog(LOG_WARNING,
                 "[obs-auto-framing] captured frames are %ux%u but the filter output is %ux%u; holding the full frame "
                 "until they match. Move Auto Framing above filters that crop or scale this source.",
                 detection_frame_width, detection_frame_height, target_frame_width, target_frame_height);
            break;
        case FrameSizeMismatch::Swapped:
            blog(LOG_WARNING,
                 "[obs-auto-framing] captured frames are %ux%u but the filter output is %ux%u, so the source's video "
                 "appears rotated, which Auto Framing does not support; holding the full frame until they match.",
                 detection_frame_width, detection_frame_height, target_frame_width, target_frame_height);
            break;
        }
    }

    // One update can acquire and release a lock, so log the acquisition first.
    if (subject_lock_acquisition.acquired) {
        blog(LOG_INFO, "%s", subject_lock_acquired_log(subject_lock_acquisition, width, height).c_str());
    }
    if (subject_lock_release.released) {
        blog(LOG_INFO, "%s", subject_lock_release_log(subject_lock_release).c_str());
    }

    set_runtime_detection_age(filter, last_detection_timestamp_ns, detection_age_ms, settings.detection_interval_ms,
                              tracker_runtime_state);
    const Rect rendered_crop = filter->render_enabled && obs_source_enabled(filter->source)
                                   ? crop
                                   : framing_full_crop({static_cast<float>(width), static_cast<float>(height)});
    set_runtime_tracking_stats(filter, settings.tracking_algorithm, active_tracks.size(), lost_track_count,
                               active_track_confidence_for_runtime(active_tracks), tracker_diagnostics, rendered_crop,
                               width, height, operator_state);
    {
        std::lock_guard<std::mutex> runtime_lock(filter->runtime_mutex);
        filter->runtime.pose_state = pose_framing_state_name(pose_anchor_runtime.state);
        filter->runtime.pose_associated_track_id = pose_anchor_runtime.active_track_id;
        filter->runtime.pose_acquisition_count = pose_anchor_runtime.candidate_valid_results;
        filter->runtime.pose_hold_age_ms =
            pose_anchor_runtime.hold_start_ns == 0
                ? 0
                : static_cast<uint32_t>((now - pose_anchor_runtime.hold_start_ns) / 1000000ULL);
        filter->runtime.pose_result_age_ms =
            pose_anchor_runtime.last_valid_pose_ns == 0
                ? 0.0
                : static_cast<double>(now - pose_anchor_runtime.last_valid_pose_ns) / 1000000.0;
        filter->runtime.pose_anchor_method =
            pose_anchor_runtime.stable_anchor.valid
                ? pose_anchor_method_to_string(pose_anchor_runtime.stable_anchor.method)
                : "track box fallback";
        if (!pose_anchor_runtime.fallback_reason.empty())
            filter->runtime.pose_reason = pose_anchor_runtime.fallback_reason;
    }
    ReacquisitionInput reacquisition_input;
    reacquisition_input.now_ns = now;
    reacquisition_input.occlusion_hold = tracker_diagnostics.occlusion_hold_active;
    reacquisition_input.locked_subject_missing = locked_subject_missing;
    reacquisition_input.low_confidence_update = framed_low_confidence;
    reacquisition_input.stale_detection = !has_detection_update && last_detection_timestamp_ns != 0 &&
                                          detection_age_ms > stale_detection_age_threshold_ms(effective_interval_ms);
    reacquisition_input.recently_lost_recovery = tracker_diagnostics.recently_lost_track_recovery_active;
    const ByteTrackConfig confidence_config = bytetrack_config_from_settings(settings);
    reacquisition_input.high_confidence_confirmation =
        has_detection_update && !active_tracks.empty() &&
        active_track_confidence_for_runtime(active_tracks) >= confidence_config.track_high_thresh &&
        !framed_low_confidence;
    reacquisition_input.detection_update = has_detection_update;
    {
        std::lock_guard<std::mutex> adaptive_lock(filter->reacquisition_mutex);
        update_reacquisition_runtime(filter->reacquisition, reacquisition_config, reacquisition_input);
        reacquisition_runtime = filter->reacquisition;
        smoothed_inference_ms = filter->smoothed_inference_ms;
    }
    bool next_inference_budget_limited = false;
    const uint32_t next_effective_interval_ms = effective_detection_interval_ms(
        reacquisition_config, reacquisition_runtime, smoothed_inference_ms, &next_inference_budget_limited);
    set_runtime_reacquisition_stats(filter, reacquisition_config, reacquisition_runtime, next_effective_interval_ms,
                                    next_inference_budget_limited, detector_candidate_floor_for_settings(settings), now,
                                    has_detection_update);
    record_crop_motion_performance(filter, now, crop_motion, has_detection_update, width, height);

    if (tracker_runtime_state != TrackerRuntimeState::Detecting && last_detection_timestamp_ns != 0 &&
        detection_age_ms > stale_detection_age_threshold_ms(settings.detection_interval_ms) &&
        (filter->last_detection_age_log_ns == 0 || now - filter->last_detection_age_log_ns >= 2000000000ULL)) {
        blog(LOG_DEBUG,
             "[obs-auto-framing] detection age %.0f ms exceeds %.0f ms; tracker=%s model=%s interval=%u ms "
             "active=%zu lost=%zu",
             detection_age_ms, stale_detection_age_threshold_ms(settings.detection_interval_ms),
             tracker_runtime_state_display(tracker_runtime_state),
             detector_model_quality_display(settings.detector_model_quality), settings.detection_interval_ms,
             active_tracks.size(), lost_track_count);
        filter->last_detection_age_log_ns = now;
    }

    const auto update = debug_overlay_update(settings.debug_overlay, filter->debug_data_published);
    if (update == DebugOverlayUpdate::Publish) {
        DebugOverlayData debug_data;
        {
            std::lock_guard<std::mutex> lock(filter->detection_result_mutex);
            debug_data.detections = filter->latest_detections;
        }
        debug_data.tracks = active_tracks;
        for (const PersonTrack& track : debug_tracks) {
            if (track.state == TrackState::Lost) {
                debug_data.lost_tracks.push_back(track);
            }
        }
        debug_data.current_crop = crop;
        debug_data.target_crop = target_crop;
        debug_data.dead_zone = settings.dead_zone;
        debug_data.tracking_algorithm = settings.tracking_algorithm;
        debug_data.subject_lock_mode = settings.subject_lock_mode;
        {
            std::lock_guard<std::mutex> tracking_lock(filter->tracking_mutex);
            debug_data.locked_track_ids = filter->subject_lock.locked_track_ids;
            debug_data.ignored_detection_count = filter->subject_lock.ignored_detection_count;
            debug_data.subject_lock_lost = filter->subject_lock.locked_subject_lost;
        }
        debug_data.active_track_count = active_tracks.size();
        debug_data.lost_track_count = lost_track_count;
        {
            std::lock_guard<std::mutex> lock(filter->debug_mutex);
            filter->debug_data = std::move(debug_data);
        }
        filter->debug_data_published = true;
    } else if (update == DebugOverlayUpdate::Clear) {
        std::lock_guard<std::mutex> lock(filter->debug_mutex);
        filter->debug_data = {};
        filter->debug_data_published = false;
    }

    if (settings.debug_overlay && (filter->last_crop_log_ns == 0 || now - filter->last_crop_log_ns >= 2000000000ULL)) {
        blog(LOG_INFO,
             "[obs-auto-framing] crop current=(%.1f, %.1f %.1fx%.1f) target=(%.1f, %.1f %.1fx%.1f) tracker=%s "
             "active=%zu lost=%zu detection_update=%d raw_target_delta_px=%.1f target_delta_px=%.1f "
             "current_delta_px=%.1f target_jump_limited=%d",
             crop.x, crop.y, crop.width, crop.height, target_crop.x, target_crop.y, target_crop.width,
             target_crop.height, tracking_algorithm_short_display(settings.tracking_algorithm), active_tracks.size(),
             lost_track_count, has_detection_update ? 1 : 0, crop_motion.raw_target_delta_px,
             crop_motion.target_delta_px, crop_motion.current_delta_px, crop_motion.target_jump_limited ? 1 : 0);
        filter->last_crop_log_ns = now;
    }

    submit_runtime_observation(filter, settings, now, width, height, has_detection_update, active_tracks, debug_tracks,
                               presenter_track_id, presenter_box, presenter_state, rendered_crop, target_crop,
                               crop_replay, identity);
    maybe_log_pipeline_performance(filter, settings, now);
}

void auto_framing_video_tick(void* data, float seconds) noexcept {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    bool refresh_framing_properties = false;
    contain_callback_void(
        [&] {
            auto_framing_video_tick_impl(data, seconds, refresh_framing_properties);
            if (refresh_framing_properties)
                obs_source_update_properties(filter->source);
        },
        [filter](CallbackExceptionClass exception) noexcept {
            latch_callback_fault(filter, CallbackBoundary::VideoTick, exception);
        });
    if (current_filter_faulted(filter)) {
        log_filter_fault_once(filter);
    }
}

void filter_passthrough_noexcept(AutoFramingFilter* filter) noexcept {
    if (filter == nullptr || filter->source == nullptr) {
        return;
    }
    try {
        obs_source_skip_video_filter(filter->source);
    } catch (...) {
    }
}

void auto_framing_video_render_impl(void* data, gs_effect_t* effect) {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    if (filter == nullptr) {
        return;
    }

    if (current_worker_stopping(filter) ||
        filter_fault_requires_passthrough(current_worker_fault(filter), current_callback_fault(filter))) {
        log_filter_fault_once(filter);
        obs_source_skip_video_filter(filter->source);
        return;
    }

    AutoFramingSettings settings;
    {
        std::lock_guard<std::mutex> lock(filter->settings_mutex);
        settings = filter->settings;
    }

    uint32_t width = filter->source_width.load(std::memory_order_relaxed);
    uint32_t height = filter->source_height.load(std::memory_order_relaxed);

    obs_source_t* target = target_for(filter);
    if (target != nullptr) {
        const uint32_t render_width = obs_source_get_width(target);
        const uint32_t render_height = obs_source_get_height(target);
        if (render_width > 0 && render_height > 0) {
            width = render_width;
            height = render_height;
            filter->source_width.store(width, std::memory_order_relaxed);
            filter->source_height.store(height, std::memory_order_relaxed);
        }
    }

    if (!settings.auto_framing_enabled) {
        obs_source_skip_video_filter(filter->source);
        return;
    }

    Rect crop{filter->crop_x.load(std::memory_order_relaxed), filter->crop_y.load(std::memory_order_relaxed),
              filter->crop_width.load(std::memory_order_relaxed), filter->crop_height.load(std::memory_order_relaxed)};

    if (!crop.valid() && width > 0 && height > 0) {
        crop = {0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height)};
    }

    if (!filter->render_enabled) {
        obs_source_skip_video_filter(filter->source);
        return;
    }

    DebugOverlayData debug_data;
    if (settings.debug_overlay) {
        std::lock_guard<std::mutex> lock(filter->debug_mutex);
        debug_data = filter->debug_data;
    }

    if (current_worker_stopping(filter) ||
        filter_fault_requires_passthrough(current_worker_fault(filter), current_callback_fault(filter))) {
        log_filter_fault_once(filter);
        obs_source_skip_video_filter(filter->source);
        return;
    }

    filter->renderer.render(filter->source, crop, width, height, settings.debug_overlay, debug_data, effect);
}

void auto_framing_video_render(void* data, gs_effect_t* effect) noexcept {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    const CallbackExceptionClass exception =
        contain_callback_void([&] { auto_framing_video_render_impl(data, effect); },
                              [filter](CallbackExceptionClass fault) noexcept {
                                  latch_callback_fault(filter, CallbackBoundary::VideoRender, fault);
                              });
    if (exception != CallbackExceptionClass::None) {
        filter_passthrough_noexcept(filter);
    }
    if (current_worker_stopping(filter))
        return;
    if (current_filter_faulted(filter)) {
        log_filter_fault_once(filter);
    }
}

struct obs_source_frame* auto_framing_filter_video_impl(void* data, struct obs_source_frame* frame) {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    if (filter == nullptr || frame == nullptr) {
        return frame;
    }

    if (current_worker_stopping(filter))
        return frame;

    if (filter->runtime_observation != nullptr)
        filter->runtime_observation->record_source_frame(frame->timestamp);

    if (current_filter_faulted(filter)) {
        log_filter_fault_once(filter);
        return frame;
    }

    AutoFramingSettings settings;
    {
        std::lock_guard<std::mutex> lock(filter->settings_mutex);
        settings = filter->settings;
    }

    if (!settings.auto_framing_enabled) {
        return frame;
    }

    if (!detector_backend_uses_onnx(settings.detector_backend)) {
        return frame;
    }

    const bool yolo26m = settings.model_family == ModelFamily::YoloExperimental &&
                         settings.detector_model_quality == DetectorModelQuality::Yolo26mExperimental;
    const ReacquisitionConfig reacquisition_config = reacquisition_config_for(yolo26m, settings.detection_interval_ms);
    ReacquisitionRuntime reacquisition_runtime;
    double smoothed_inference_ms = 0.0;
    {
        std::lock_guard<std::mutex> adaptive_lock(filter->reacquisition_mutex);
        reacquisition_runtime = filter->reacquisition;
        smoothed_inference_ms = filter->smoothed_inference_ms;
    }

    const uint64_t now = os_gettime_ns();
    bool pending_frame_available = false;
    {
        std::lock_guard<std::mutex> lock(filter->worker_mutex);
        pending_frame_available = filter->pending_frame_available;
    }

    CaptureSchedulingState schedule;
    schedule.auto_framing_enabled = settings.auto_framing_enabled;
    schedule.onnx_backend = true;
    schedule.worker_enabled = filter->worker_enabled;
    schedule.worker_faulted = current_filter_faulted(filter);
    schedule.stop_worker = current_worker_stopping(filter);
    schedule.pending_frame_available = pending_frame_available;
    schedule.now_ns = now;
    schedule.last_submit_ns = filter->last_submit_ns.load(std::memory_order_relaxed);
    schedule.detection_interval_ms =
        capture_gate_interval_ms(reacquisition_config, reacquisition_runtime, smoothed_inference_ms);
    {
        std::lock_guard<std::mutex> lock(filter->latest_frame_mutex);
        if (filter->has_latest_frame && schedule.last_submit_ns != 0 &&
            filter->latest_frame_capture_ns <= schedule.last_submit_ns) {
            filter->has_latest_frame = false;
            filter->latest_frame_capture_ns = 0;
        }
        filter->latest_source_frame_ns = now;
        schedule.captured_frame_available = filter->has_latest_frame && filter->latest_frame.has_planes();
    }

    if (!should_capture_detection_frame(schedule)) {
        record_onnx_capture_skip(filter, now, frame->format, frame->width, frame->height);
        return frame;
    }

    const uint64_t capture_start_ns = now;
    bool captured_frame = false;
    SourceFrameLayoutValidation capture_validation;
    {
        std::lock_guard<std::mutex> lock(filter->latest_frame_mutex);
        if (current_worker_stopping(filter))
            return frame;
        captured_frame = copy_source_frame_to_snapshot(frame, filter->latest_frame, &capture_validation);
        if (captured_frame) {
            filter->latest_frame.capture_monotonic_ns = capture_start_ns;
            filter->latest_frame_capture_ns = capture_start_ns;
            filter->has_latest_frame = true;
        } else {
            filter->latest_frame_capture_ns = 0;
            filter->has_latest_frame = false;
        }
    }
    const uint64_t capture_end_ns = os_gettime_ns();

    if (current_worker_stopping(filter))
        return frame;

    if (!captured_frame) {
        record_onnx_capture_skip(filter, capture_end_ns, frame->format, frame->width, frame->height);
        const bool already_logged = filter->unsupported_frame_logged.exchange(true);
        if (!already_logged) {
            blog(LOG_WARNING,
                 "[obs-auto-framing] invalid source frame layout for ONNX capture: format=%d (%s) size=%ux%u "
                 "linesizes=%s error=%d plane=%zu actual=%zu required=%zu",
                 static_cast<int>(frame->format), get_video_format_name(frame->format), frame->width, frame->height,
                 source_frame_linesizes_to_string(frame).c_str(), static_cast<int>(capture_validation.error),
                 capture_validation.plane, capture_validation.actual_linesize, capture_validation.required_linesize);
        }
        set_runtime_status(filter, RuntimeStatus::Error,
                           invalid_source_frame_layout_detail(frame->format, capture_validation));
        return frame;
    }

    const double capture_ms = static_cast<double>(capture_end_ns - capture_start_ns) / 1000000.0;
    record_capture_performance(filter, capture_end_ns, capture_ms, frame->format, frame->width, frame->height);

    const bool already_logged = filter->captured_frame_logged.exchange(true);
    if (!already_logged) {
        blog(LOG_INFO,
             "[obs-auto-framing] captured first source frame for ONNX detection: source_format=%d (%s) size=%ux%u "
             "linesizes=%s",
             static_cast<int>(frame->format), get_video_format_name(frame->format), frame->width, frame->height,
             source_frame_linesizes_to_string(frame).c_str());
    }

    return frame;
}

struct obs_source_frame* auto_framing_filter_video(void* data, struct obs_source_frame* frame) noexcept {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    struct obs_source_frame* result = contain_callback_value<struct obs_source_frame*>(
        [&] { return auto_framing_filter_video_impl(data, frame); }, frame,
        [filter](CallbackExceptionClass exception) noexcept {
            latch_callback_fault(filter, CallbackBoundary::FilterVideo, exception);
        });
    if (current_filter_faulted(filter)) {
        log_filter_fault_once(filter);
    }
    return result;
}

uint32_t auto_framing_get_width(void* data) noexcept {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    if (filter == nullptr) {
        return 0;
    }

    return std::max<uint32_t>(1, filter->source_width.load(std::memory_order_relaxed));
}

uint32_t auto_framing_get_height(void* data) noexcept {
    AutoFramingFilter* filter = static_cast<AutoFramingFilter*>(data);
    if (filter == nullptr) {
        return 0;
    }

    return std::max<uint32_t>(1, filter->source_height.load(std::memory_order_relaxed));
}

static_assert(noexcept(auto_framing_get_name(nullptr)));
static_assert(noexcept(auto_framing_defaults(nullptr)));
static_assert(noexcept(auto_framing_properties(nullptr)));
static_assert(noexcept(auto_framing_create(nullptr, nullptr)));
static_assert(noexcept(auto_framing_destroy(nullptr)));
static_assert(noexcept(auto_framing_update(nullptr, nullptr)));
static_assert(noexcept(auto_framing_video_tick(nullptr, 0.0f)));
static_assert(noexcept(auto_framing_filter_video(nullptr, nullptr)));
static_assert(noexcept(auto_framing_video_render(nullptr, nullptr)));
static_assert(noexcept(auto_framing_get_width(nullptr)));
static_assert(noexcept(auto_framing_get_height(nullptr)));
static_assert(noexcept(refresh_runtime_status_clicked(nullptr, nullptr, nullptr)));
static_assert(noexcept(model_family_modified(nullptr, nullptr, nullptr, nullptr)));
static_assert(noexcept(user_preset_modified(nullptr, nullptr, nullptr, nullptr)));
static_assert(noexcept(lock_current_subject_clicked(nullptr, nullptr, nullptr)));
static_assert(noexcept(unlock_subject_clicked(nullptr, nullptr, nullptr)));

} // namespace

RuntimeStatusSnapshot copy_runtime_status(void* filter_data) {
    const RuntimeInfo runtime = runtime_info_for(filter_data);
    RuntimeStatusSnapshot snapshot;
    snapshot.timestamp_ns = os_gettime_ns();
    snapshot.plugin_version = plugin_runtime_version_display();
    snapshot.auto_framing_enabled = runtime.auto_framing_enabled;
    snapshot.operator_state = runtime.operator_state;
    snapshot.status = runtime.faulted ? RuntimeStatus::Fault : runtime.status;
    snapshot.status_text = runtime_status_detail(runtime);
    snapshot.backend = runtime.detector_backend;
    snapshot.fallback = runtime.detector_fallback_reason;
    snapshot.gpu_name = runtime.detector_gpu_name;
    snapshot.candidate_count = runtime.last_detection_count;
    snapshot.last_consumed_ns = runtime.last_consumed_ns;
    snapshot.last_confirmation_ns = runtime.last_high_confidence_confirmation_ns;
    snapshot.inference_ms = runtime.last_inference_ms;
    snapshot.interval_ms = runtime.effective_detection_interval_ms;
    snapshot.results_total = runtime.results_total;
    snapshot.confirmed_results_total = runtime.confirmed_results_total;
    snapshot.active_tracks = runtime.active_track_count;
    snapshot.lost_tracks = runtime.lost_track_count;
    snapshot.tracker_state = runtime.tracker_runtime_state;
    snapshot.reacquisition_state = runtime.reacquisition_state;
    snapshot.subject_lock = runtime.subject_lock_mode;
    snapshot.subject_locked = !runtime.locked_track_ids.empty();
    snapshot.crop = runtime.current_crop;
    snapshot.source_width = runtime.source_width;
    snapshot.source_height = runtime.source_height;
    return snapshot;
}

void register_auto_framing_filter(bool directml_available) {
    directml_available_for_processing = directml_available;
    blog(LOG_INFO, "[obs-auto-framing] registering Auto Framing filter");

    struct obs_source_info info = {};
    info.id = auto_framing_filter_id;
    info.type = OBS_SOURCE_TYPE_FILTER;
    info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB;
    info.get_name = auto_framing_get_name;
    info.create = auto_framing_create;
    info.destroy = auto_framing_destroy;
    info.get_defaults = auto_framing_defaults;
    info.get_properties = auto_framing_properties;
    info.update = auto_framing_update;
    info.load = auto_framing_load;
    info.save = auto_framing_save;
    info.video_tick = auto_framing_video_tick;
    info.filter_video = auto_framing_filter_video;
    info.video_render = auto_framing_video_render;
    info.get_width = auto_framing_get_width;
    info.get_height = auto_framing_get_height;

    obs_register_source(&info);
    blog(LOG_INFO, "[obs-auto-framing] Auto Framing filter registered");
}

} // namespace autoframing
