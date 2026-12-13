#pragma once

#include "geometry.hpp"
#include "crop_controller.hpp"
#include "presenter_state.hpp"
#include "subject_lock.hpp"
#include "tracker/bytetrack_tracker.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

namespace autoframing {

inline constexpr uint32_t runtime_observation_schema_version = 1;
inline constexpr size_t runtime_observation_default_queue_capacity = 512;
inline constexpr size_t runtime_observation_min_queue_capacity = 32;
inline constexpr size_t runtime_observation_max_queue_capacity = 4096;
inline constexpr size_t runtime_observation_max_track_ids = 64;
inline constexpr size_t runtime_observation_max_text_bytes = 192;
inline constexpr const char* presenter_state_csv_filename = "presenter_state_v5.csv";
inline constexpr const char* presenter_state_partial_filename = "presenter_state_v5.csv.partial";
inline constexpr const char* identity_state_csv_filename = "identity_state_v1.csv";
inline constexpr const char* identity_state_partial_filename = "identity_state_v1.csv.partial";
inline constexpr const char* runtime_observation_csv_filename = "runtime_observation_v1.csv";
inline constexpr const char* runtime_observation_partial_filename = "runtime_observation_v1.csv.partial";
inline constexpr const char* runtime_observation_completion_filename = "runtime_observation_v1.complete";
inline constexpr const char* runtime_observation_completion_partial_filename =
    "runtime_observation_v1.complete.partial";

struct RuntimeObservationConfig {
    bool enabled = false;
    std::filesystem::path output_directory;
    size_t queue_capacity = runtime_observation_default_queue_capacity;
    std::string warning;
};

RuntimeObservationConfig resolve_runtime_observation_config(bool private_dev_lab_build, const char* output_directory,
                                                            const char* queue_capacity);

struct RuntimeObservationIdList {
    std::array<int, runtime_observation_max_track_ids> values{};
    size_t count = 0;
    bool truncated = false;
};

RuntimeObservationIdList make_runtime_observation_id_list(const std::vector<int>& ids);
void add_runtime_observation_id(RuntimeObservationIdList& list, int id) noexcept;

struct RuntimeObservationText {
    std::array<char, runtime_observation_max_text_bytes> value{};
    uint16_t size = 0;
    bool truncated = false;
};

bool set_runtime_observation_text(RuntimeObservationText& destination, std::string_view value) noexcept;

struct RuntimeObservationSourceFrame {
    bool available = false;
    uint64_t timestamp_ns = 0;
    uint64_t sequence = 0;
    uint64_t discontinuity_count = 0;
};

// Captured before update under tracking_mutex; telemetry/replay only.
struct RuntimeObservationCropReplay {
    uint64_t crop_update_sequence = 0;
    bool had_crop = false;
    float tick_seconds = 0.0f;
    FramingPreset framing_preset = FramingPreset::Balanced;
    double min_zoom = 1.0;
    double max_zoom = 1.0;
    double dead_zone = 0.0;
    double tracking_speed = 0.0;
    Rect prev_current;
    Rect prev_target;
    CropSteadyState steady;
};

inline constexpr size_t runtime_observation_max_identity_detections = 32;
inline constexpr size_t runtime_observation_max_identity_tracks = 16;

template <typename Entry, size_t Capacity> struct RuntimeObservationList {
    std::array<Entry, Capacity> values{};
    size_t count = 0;
    bool truncated = false;

    void capture(const std::vector<Entry>& input) noexcept {
        count = std::min(input.size(), Capacity);
        truncated = input.size() > Capacity;
        std::copy_n(input.begin(), count, values.begin());
    }
};

enum class RuntimeObservationCallKind { None, Update, Predict };

struct RuntimeObservationTrackerCall {
    uint64_t sequence = 0;
    RuntimeObservationCallKind kind = RuntimeObservationCallKind::None;
    TrackingMode tracking_mode = TrackingMode::Presenter;
    SubjectLockMode lock_mode = SubjectLockMode::Off;
    uint64_t reset_count = 0;
    uint64_t lock_external_change_count = 0;
    uint64_t now_ns = 0;
    uint64_t capture_ns = 0;
    uint32_t auto_release_ms = 0;
    ByteTrackConfig config;
    RuntimeObservationList<Detection, runtime_observation_max_identity_detections> detections;
};

// The field order is part of the identity CSV contract.
template <typename Config, typename Visitor> void visit_identity_config(Config& config, Visitor visit) {
    visit("detector_candidate_floor", config.detector_candidate_floor);
    visit("track_high_thresh", config.track_high_thresh);
    visit("track_low_thresh", config.track_low_thresh);
    visit("new_track_thresh", config.new_track_thresh);
    visit("match_thresh", config.match_thresh);
    visit("track_buffer_frames", config.track_buffer_frames);
    visit("active_track_low_confidence_floor", config.active_track_low_confidence_floor);
    visit("locked_track_low_confidence_floor", config.locked_track_low_confidence_floor);
    visit("occlusion_hold_ms", config.occlusion_hold_ms);
    visit("locked_occlusion_hold_ms", config.locked_occlusion_hold_ms);
    visit("occlusion_prediction_decay", config.occlusion_prediction_decay);
    visit("prediction_drift_guard_ms", config.prediction_drift_guard_ms);
    visit("prediction_hold_ms", config.prediction_hold_ms);
    visit("correction_position_gain", config.correction_position_gain);
    visit("correction_velocity_gain", config.correction_velocity_gain);
    visit("delayed_correction_position_gain", config.delayed_correction_position_gain);
    visit("delayed_correction_velocity_gain", config.delayed_correction_velocity_gain);
    visit("delayed_correction_ms", config.delayed_correction_ms);
    visit("detection_result_latency_ms", config.detection_result_latency_ms);
    visit("large_residual_ratio", config.large_residual_ratio);
    visit("recently_lost_recovery_ms", config.recently_lost_recovery_ms);
    visit("locked_recently_lost_recovery_ms", config.locked_recently_lost_recovery_ms);
}

struct RuntimeObservationLockState {
    RuntimeObservationIdList ids;
    bool lost = false;
    uint64_t lost_since_ns = 0;
    bool suppressed = false;
    size_t ignored = 0;
};

void append_runtime_observation_identity_id(RuntimeObservationIdList& list, int id) noexcept;

RuntimeObservationLockState capture_runtime_observation_lock(const SubjectLockState& state) noexcept;

struct RuntimeObservationIdentity {
    TrackingAlgorithm algorithm = TrackingAlgorithm::ByteTrack;
    RuntimeObservationLockState pre_lock;
    RuntimeObservationTrackerCall call;
    bool allow_new_tracks = true;
    RuntimeObservationIdList option_locked_ids;
    RuntimeObservationList<PersonTrack, runtime_observation_max_identity_tracks> tracks;
    RuntimeObservationIdList returned_ids;
    RuntimeObservationLockState lock;
    bool released = false;
    RuntimeObservationIdList released_ids;
    uint64_t release_lost_ms = 0;
    TrackerDiagnostics diagnostics;
    int presenter_track_id = -1;
    RuntimeObservationTrackerCall previous_call;
};

struct RuntimeObservationSample {
    uint64_t observation_timestamp_ns = 0;
    RuntimeObservationSourceFrame source_frame;
    uint64_t pipeline_generation = 0;

    uint32_t source_width = 0;
    uint32_t source_height = 0;
    uint32_t detector_interval_configured_ms = 0;
    uint32_t detector_interval_effective_ms = 0;
    double capture_fps = 0.0;
    double detector_submit_fps = 0.0;
    double capture_skip_fps = 0.0;
    uint64_t capture_total = 0;
    uint64_t detector_submit_total = 0;
    uint64_t capture_skip_total = 0;
    double capture_ms_avg = 0.0;
    double detector_inference_last_ms = 0.0;
    double detector_inference_smoothed_ms = 0.0;
    double detection_result_latency_last_ms = 0.0;
    double detection_result_latency_avg_ms = 0.0;
    double detection_age_ms = 0.0;
    uint64_t detection_count = 0;
    bool detection_result_consumed = false;
    bool captured_frame_available = false;
    bool detector_frame_pending = false;
    bool detector_worker_busy = false;

    RuntimeObservationText tracker_state;
    uint64_t active_track_count = 0;
    uint64_t lost_track_count = 0;
    int presenter_track_id = -1;
    Rect presenter_box;
    RuntimeObservationIdList active_track_ids;
    RuntimeObservationIdList lost_track_ids;

    RuntimeObservationText subject_lock_mode;
    RuntimeObservationIdList locked_track_ids;
    bool subject_lock_lost = false;
    uint64_t ignored_detection_count = 0;

    RuntimeObservationText reacquisition_state;
    RuntimeObservationText reacquisition_reason;
    uint32_t reacquisition_burst_interval_ms = 0;
    bool inference_budget_limited = false;
    uint32_t reacquisition_last_duration_ms = 0;
    uint32_t reacquisition_success_total = 0;
    uint32_t reacquisition_failure_total = 0;
    uint64_t low_confidence_candidate_count = 0;
    uint64_t low_confidence_match_count = 0;
    bool occlusion_hold_active = false;
    uint32_t occlusion_hold_age_ms = 0;
    bool recently_lost_recovery_active = false;
    bool locked_subject_reacquired = false;

    bool pose_enabled = false;
    RuntimeObservationText pose_state;
    RuntimeObservationText pose_reason;
    int pose_track_id = -1;
    uint32_t pose_interval_configured_ms = 0;
    uint32_t pose_interval_effective_ms = 0;
    double pose_inference_last_ms = 0.0;
    double pose_inference_smoothed_ms = 0.0;
    double pose_result_age_ms = 0.0;
    uint32_t pose_acquisition_count = 0;
    uint32_t pose_hold_age_ms = 0;
    RuntimeObservationText pose_anchor_method;

    Rect current_crop;
    Rect target_crop;
    PresenterState presenter_state;
    RuntimeObservationCropReplay crop_replay;
    RuntimeObservationIdentity identity;
};

static_assert(std::is_trivially_copyable_v<RuntimeObservationSample>,
              "Runtime observation queue entries must remain fixed-storage POD values");

struct RuntimeObservationCounters {
    uint64_t enqueued = 0;
    uint64_t written = 0;
    uint64_t dropped = 0;
    uint64_t errors = 0;
};

const std::string& presenter_state_csv_header();
std::string serialize_presenter_state_sample(const std::string& session_id, uint64_t sample_sequence,
                                             const RuntimeObservationSample& sample);

const std::string& identity_state_csv_header();
std::string serialize_identity_state_sample(const std::string& session_id, uint64_t sample_sequence,
                                            const RuntimeObservationSample& sample);

const std::string& runtime_observation_csv_header();
const std::string& runtime_observation_completion_header();
std::string serialize_runtime_observation_sample(const std::string& session_id, uint64_t sample_sequence,
                                                 const RuntimeObservationSample& sample,
                                                 const RuntimeObservationCounters& counters);
std::string serialize_runtime_observation_completion(const std::string& session_id,
                                                     const RuntimeObservationCounters& counters,
                                                     uint64_t final_sample_sequence);

class RuntimeObservationSink {
  public:
    virtual ~RuntimeObservationSink() = default;
    virtual bool write(const std::string& text) = 0;
    virtual bool flush() = 0;
    virtual bool close_data() = 0;
    virtual bool publish_completion(const std::string& text) = 0;
    virtual bool publish_canonical() = 0;
    // Optional diagnostic channel: existing sinks keep their v1-only behavior.
    virtual bool presenter_sidecar_enabled() const noexcept { return false; }
    virtual bool open_presenter_sidecar() { return true; }
    virtual bool write_presenter_sidecar(const std::string&) { return true; }
    virtual bool flush_presenter_sidecar() { return true; }
    virtual bool close_presenter_sidecar() { return true; }
    virtual bool publish_presenter_sidecar() { return true; }
    virtual bool identity_sidecar_enabled() const noexcept { return false; }
    virtual bool open_identity_sidecar() { return true; }
    virtual bool write_identity_sidecar(const std::string&) { return true; }
    virtual bool flush_identity_sidecar() { return true; }
    virtual bool close_identity_sidecar() { return true; }
    virtual bool publish_identity_sidecar() { return true; }
};

using RuntimeObservationSinkFactory = std::function<std::unique_ptr<RuntimeObservationSink>(
    const RuntimeObservationConfig&, std::string& session_id, std::string& warning)>;
using RuntimeObservationErrorReporter = std::function<void(const std::string&)>;

class RuntimeObservation {
  public:
    ~RuntimeObservation();
    RuntimeObservation(const RuntimeObservation&) = delete;
    RuntimeObservation& operator=(const RuntimeObservation&) = delete;

    bool try_submit(const RuntimeObservationSample& sample);
    void record_source_frame(uint64_t timestamp_ns);
    bool try_source_frame_snapshot(RuntimeObservationSourceFrame& snapshot) const noexcept;
    void record_drop() noexcept;
    bool active() const noexcept { return active_.load(std::memory_order_acquire); }
    RuntimeObservationCounters counters() const;
    const std::string& session_id() const { return session_id_; }
    void shutdown();

  private:
    friend struct RuntimeObservationTestAccess;
    friend std::unique_ptr<RuntimeObservation> create_runtime_observation(const RuntimeObservationConfig&, std::string&,
                                                                          RuntimeObservationErrorReporter,
                                                                          RuntimeObservationSinkFactory);

    RuntimeObservation(RuntimeObservationConfig config, std::unique_ptr<RuntimeObservationSink> sink,
                       std::string session_id, RuntimeObservationErrorReporter error_reporter);
    void writer_loop() noexcept;
    void writer_loop_impl();
    void report_writer_error(const char* detail) noexcept;

    RuntimeObservationConfig config_;
    std::unique_ptr<RuntimeObservationSink> sink_;
    std::string session_id_;
    RuntimeObservationErrorReporter error_reporter_;
    std::vector<RuntimeObservationSample> queue_;
    size_t queue_head_ = 0;
    size_t queue_size_ = 0;
    mutable std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::thread writer_thread_;
    bool stop_ = false;
    std::atomic<bool> active_{true};
    std::atomic<uint64_t> enqueued_{0};
    std::atomic<uint64_t> written_{0};
    std::atomic<uint64_t> dropped_{0};
    std::atomic<uint64_t> errors_{0};
    std::atomic<uint64_t> source_timestamp_ns_{0};
    std::atomic<uint64_t> source_sequence_{0};
    std::atomic<uint64_t> source_discontinuities_{0};
    std::atomic<uint64_t> source_snapshot_version_{0};
};

struct RuntimeObservationSnapshotSource {
    std::mutex* mutex = nullptr;
    void* context = nullptr;
    void (*copy)(void* context, RuntimeObservationSample& sample) noexcept = nullptr;
};

bool try_begin_runtime_observation_sample(RuntimeObservation* observation, RuntimeObservationSample& sample) noexcept;
bool try_collect_runtime_observation_snapshots(RuntimeObservation* observation, RuntimeObservationSample& sample,
                                               const RuntimeObservationSnapshotSource* sources,
                                               size_t source_count) noexcept;

inline bool submit_runtime_observation_sample(RuntimeObservation* observation, const RuntimeObservationSample& sample) {
    return observation != nullptr && observation->try_submit(sample);
}

std::unique_ptr<RuntimeObservation> create_runtime_observation(const RuntimeObservationConfig& config,
                                                               std::string& warning,
                                                               RuntimeObservationErrorReporter error_reporter = {},
                                                               RuntimeObservationSinkFactory sink_factory = {});

} // namespace autoframing
