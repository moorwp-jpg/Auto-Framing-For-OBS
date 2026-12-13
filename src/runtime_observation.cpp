#include "runtime_observation.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <system_error>

namespace autoframing {
namespace {

std::atomic<uint64_t> session_counter{0};

std::string normalize_csv_text(const std::string& value) {
    std::string normalized = value;
    for (char& character : normalized) {
        if (character == '\r' || character == '\n' || character == '\t')
            character = ' ';
    }
    return normalized;
}

std::string csv_string(const std::string& value) {
    const std::string normalized = normalize_csv_text(value);
    if (normalized.find_first_of(",\"") == std::string::npos)
        return normalized;

    std::string escaped = "\"";
    for (const char character : normalized) {
        if (character == '\"')
            escaped += "\"\"";
        else
            escaped += character;
    }
    escaped += '\"';
    return escaped;
}

std::string id_list_string(const RuntimeObservationIdList& list) {
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    for (size_t index = 0; index < list.count; ++index) {
        if (index != 0)
            stream << ';';
        stream << list.values[index];
    }
    return stream.str();
}

std::string observation_text_string(const RuntimeObservationText& text) {
    return std::string(text.value.data(), text.size);
}

class FileRuntimeObservationSink final : public RuntimeObservationSink {
  public:
    explicit FileRuntimeObservationSink(const std::filesystem::path& session_directory)
        : partial_data_path_(session_directory / runtime_observation_partial_filename),
          canonical_data_path_(session_directory / runtime_observation_csv_filename),
          partial_completion_path_(session_directory / runtime_observation_completion_partial_filename),
          completion_path_(session_directory / runtime_observation_completion_filename),
          stream_(partial_data_path_, std::ios::binary) {}

    bool ready() const { return stream_.is_open() && stream_.good(); }
    bool write(const std::string& text) override {
        stream_ << text;
        return stream_.good();
    }
    bool flush() override {
        stream_.flush();
        return stream_.good();
    }
    bool close_data() override {
        stream_.close();
        return !stream_.fail();
    }
    bool publish_completion(const std::string& text) override {
        std::ofstream completion(partial_completion_path_, std::ios::binary);
        if (!completion.is_open() || !completion.good())
            return false;
        completion << text;
        completion.flush();
        const bool flushed = completion.good();
        completion.close();
        if (!flushed || completion.fail())
            return false;
        std::error_code error;
        std::filesystem::rename(partial_completion_path_, completion_path_, error);
        return !error;
    }
    bool publish_canonical() override {
        std::error_code error;
        std::filesystem::rename(partial_data_path_, canonical_data_path_, error);
        return !error;
    }

    bool presenter_sidecar_enabled() const noexcept override { return true; }
    bool open_presenter_sidecar() override {
        sidecar_ = std::make_unique<std::ofstream>(partial_data_path_.parent_path() / presenter_state_partial_filename,
                                                   std::ios::binary);
        return sidecar_->is_open() && sidecar_->good();
    }
    bool write_presenter_sidecar(const std::string& text) override {
        *sidecar_ << text;
        return sidecar_->good();
    }
    bool flush_presenter_sidecar() override {
        sidecar_->flush();
        return sidecar_->good();
    }
    bool close_presenter_sidecar() override {
        sidecar_->close();
        return !sidecar_->fail();
    }
    bool publish_presenter_sidecar() override {
        std::error_code error;
        const auto directory = partial_data_path_.parent_path();
        std::filesystem::rename(directory / presenter_state_partial_filename, directory / presenter_state_csv_filename,
                                error);
        return !error;
    }

    bool identity_sidecar_enabled() const noexcept override { return true; }
    bool open_identity_sidecar() override {
        identity_sidecar_.open(partial_data_path_.parent_path() / identity_state_partial_filename, std::ios::binary);
        return identity_sidecar_.is_open() && identity_sidecar_.good();
    }
    bool write_identity_sidecar(const std::string& text) override {
        identity_sidecar_ << text;
        return identity_sidecar_.good();
    }
    bool flush_identity_sidecar() override {
        identity_sidecar_.flush();
        return identity_sidecar_.good();
    }
    bool close_identity_sidecar() override {
        identity_sidecar_.close();
        return !identity_sidecar_.fail();
    }
    bool publish_identity_sidecar() override {
        std::error_code error;
        const auto directory = partial_data_path_.parent_path();
        std::filesystem::rename(directory / identity_state_partial_filename, directory / identity_state_csv_filename,
                                error);
        return !error;
    }

  private:
    std::filesystem::path partial_data_path_;
    std::filesystem::path canonical_data_path_;
    std::filesystem::path partial_completion_path_;
    std::filesystem::path completion_path_;
    std::ofstream stream_;
    std::unique_ptr<std::ofstream> sidecar_;
    std::ofstream identity_sidecar_;
};

std::unique_ptr<RuntimeObservationSink> create_file_sink(const RuntimeObservationConfig& config,
                                                         std::string& session_id, std::string& warning) {
    std::error_code error;
    std::filesystem::create_directories(config.output_directory, error);
    if (error) {
        warning = "OBS_AUTO_FRAMING_BENCHMARK_OUTPUT_DIR could not be created; runtime observation is disabled.";
        return nullptr;
    }

    const uint64_t seed = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    const uint64_t serial = session_counter.fetch_add(1, std::memory_order_relaxed) + 1;
    std::filesystem::path session_directory;
    for (uint32_t attempt = 0; attempt < 128; ++attempt) {
        session_id = "obs-runtime-session-" + std::to_string(seed) + "-" + std::to_string(serial) + "-" +
                     std::to_string(attempt);
        session_directory = config.output_directory / session_id;
        if (std::filesystem::create_directory(session_directory, error))
            break;
        if (error) {
            warning = "OBS_AUTO_FRAMING_BENCHMARK_OUTPUT_DIR is not writable; runtime observation is disabled.";
            return nullptr;
        }
        session_directory.clear();
    }
    if (session_directory.empty()) {
        warning = "A unique runtime observation session directory could not be created; observation is disabled.";
        return nullptr;
    }

    auto sink = std::make_unique<FileRuntimeObservationSink>(session_directory);
    if (!sink->ready()) {
        warning = "The runtime observation CSV could not be opened; observation is disabled.";
        return nullptr;
    }
    return sink;
}

} // namespace

RuntimeObservationConfig resolve_runtime_observation_config(bool private_dev_lab_build, const char* output_directory,
                                                            const char* queue_capacity) {
    RuntimeObservationConfig config;
    if (output_directory == nullptr || output_directory[0] == '\0')
        return config;
    if (!private_dev_lab_build) {
        config.warning = "OBS runtime observation requires a Private Dev Lab build; configuration was ignored.";
        return config;
    }

    config.output_directory = output_directory;
    if (queue_capacity != nullptr && queue_capacity[0] != '\0') {
        size_t parsed = 0;
        const char* end = queue_capacity + std::char_traits<char>::length(queue_capacity);
        const auto result = std::from_chars(queue_capacity, end, parsed, 10);
        if (result.ec != std::errc{} || result.ptr != end) {
            config.warning = "OBS_AUTO_FRAMING_BENCHMARK_QUEUE_CAPACITY must be an integer; observation is disabled.";
            return config;
        }
        config.queue_capacity =
            std::clamp(parsed, runtime_observation_min_queue_capacity, runtime_observation_max_queue_capacity);
    }
    config.enabled = true;
    return config;
}

bool set_runtime_observation_text(RuntimeObservationText& destination, std::string_view value) noexcept {
    const size_t copied = std::min(value.size(), destination.value.size());
    if (copied != 0)
        std::copy_n(value.data(), copied, destination.value.data());
    destination.size = static_cast<uint16_t>(copied);
    destination.truncated = value.size() > copied;
    return !destination.truncated;
}

RuntimeObservationIdList make_runtime_observation_id_list(const std::vector<int>& ids) {
    RuntimeObservationIdList result;
    for (const int id : ids)
        add_runtime_observation_id(result, id);
    return result;
}

void add_runtime_observation_id(RuntimeObservationIdList& list, int id) noexcept {
    const auto begin = list.values.begin();
    const auto end = begin + static_cast<std::ptrdiff_t>(list.count);
    const auto position = std::lower_bound(begin, end, id);
    if (position != end && *position == id)
        return;
    const size_t index = static_cast<size_t>(position - begin);
    if (list.count < list.values.size()) {
        std::move_backward(begin + static_cast<std::ptrdiff_t>(index), end, end + 1);
        list.values[index] = id;
        ++list.count;
        return;
    }
    list.truncated = true;
    if (index == list.count)
        return;
    std::move_backward(begin + static_cast<std::ptrdiff_t>(index), end - 1, end);
    list.values[index] = id;
}

const std::string& presenter_state_csv_header() {
    static const std::string header =
        "schema_version,session_id,sample_sequence,observation_timestamp_ns,subject_kind,track_id,subject_x,subject_y,"
        "subject_width,subject_height,touches_left,touches_top,touches_right,touches_bottom,motion_valid,velocity_x,"
        "velocity_y,velocity_width,velocity_height,pose_usable,anchor_confidence,anchor_head_x,anchor_head_y,anchor_"
        "head_top,anchor_shoulder_width,body_valid,person_confidence,head_visible,head_x,head_y,head_confidence,head_"
        "count,shoulders_visible,shoulders_x,shoulders_y,shoulders_confidence,shoulders_count,shoulder_width,hips_"
        "visible,hips_x,hips_y,hips_confidence,hips_count,hip_width,torso_length,knees_visible,knees_x,knees_y,knees_"
        "confidence,knees_count,ankles_visible,ankles_x,ankles_y,ankles_confidence,ankles_count,facing,facing_offset,"
        "posture,"
        "posture_measured,knee_drop,scale_valid,scale_px,scale_source,scale_age_ms,apparent_extent,"
        "replay_crop_update_sequence,replay_had_crop,replay_tick_seconds,replay_framing_preset,replay_min_z"
        "oom,replay_max_zoom,replay_dead_zone,replay_tracking_speed,replay_subject_x,replay_subject_y,repla"
        "y_subject_width,replay_subject_height,replay_anchor_valid,replay_anchor_method,replay_anchor_x,rep"
        "lay_anchor_y,replay_anchor_head_top,replay_anchor_shoulder_width,replay_prev_current_x,replay_prev"
        "_current_y,replay_prev_current_width,replay_prev_current_height,replay_prev_target_x,replay_prev_t"
        "arget_y,replay_prev_target_width,replay_prev_target_height,"
        "replay_steady_has_key,replay_steady_key,replay_steady_has_offsets,replay_steady_offset_x,replay_steady_"
        "shoulder_ratio,replay_steady_weight,replay_steady_since,replay_steady_has_held,replay_steady_held_width,"
        "replay_steady_front_seen";
    return header;
}

std::string serialize_presenter_state_sample(const std::string& session_id, uint64_t sample_sequence,
                                             const RuntimeObservationSample& sample) {
    const PresenterState& p = sample.presenter_state;
    const bool subject_valid = p.has_subject() && p.subject_box.finite();
    const Rect box = subject_valid ? p.subject_box : Rect{};
    const bool motion_valid = subject_valid && p.kind == PresenterSubjectKind::SingleTrack && p.motion.valid;
    const PresenterMotion motion = motion_valid ? p.motion : PresenterMotion{};
    const bool pose_usable = subject_valid && p.pose_usable && p.pose_anchor.valid;
    const PoseFramingAnchor anchor = pose_usable ? p.pose_anchor : PoseFramingAnchor{};
    const bool body_valid = pose_usable && anchor.body.derived;
    const PoseBodyObservation body = body_valid ? anchor.body : PoseBodyObservation{};
    const char* kind = p.kind == PresenterSubjectKind::SingleTrack ? "SingleTrack"
                       : p.kind == PresenterSubjectKind::Group     ? "Group"
                                                                   : "None";
    const char* facing = body.facing == PoseFacing::Front   ? "Front"
                         : body.facing == PoseFacing::Left  ? "Left"
                         : body.facing == PoseFacing::Right ? "Right"
                         : body.facing == PoseFacing::Away  ? "Away"
                                                            : "Unknown";
    const auto number = [](double value) { return std::isfinite(value) ? value : 0.0; };
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(6);
    out << 5 << ',' << csv_string(session_id) << ',' << sample_sequence << ',' << sample.observation_timestamp_ns << ','
        << kind << ',' << (p.kind == PresenterSubjectKind::SingleTrack ? p.track_id : 0) << ',' << number(box.x) << ','
        << number(box.y) << ',' << number(box.width) << ',' << number(box.height) << ','
        << (subject_valid && p.edges.touches_left) << ',' << (subject_valid && p.edges.touches_top) << ','
        << (subject_valid && p.edges.touches_right) << ',' << (subject_valid && p.edges.touches_bottom) << ','
        << motion_valid << ',' << number(motion.velocity_x) << ',' << number(motion.velocity_y) << ','
        << number(motion.velocity_width) << ',' << number(motion.velocity_height) << ',' << pose_usable << ','
        << number(anchor.confidence) << ',' << number(anchor.head_center_x) << ',' << number(anchor.head_center_y)
        << ',' << number(anchor.estimated_head_top) << ',' << number(anchor.shoulder_width) << ',' << body_valid << ','
        << number(body.person_confidence);
    const auto region = [&](const PoseBodyRegion& r) {
        out << ',' << r.visible << ',' << number(r.x) << ',' << number(r.y) << ',' << number(r.confidence) << ','
            << r.valid_keypoint_count;
    };
    region(body.head);
    region(body.shoulders);
    out << ',' << number(body.shoulder_width);
    region(body.hips);
    out << ',' << number(body.hip_width) << ',' << number(body.torso_length);
    region(body.knees);
    region(body.ankles);
    out << ',' << facing << ',' << number(body.facing_offset);
    const auto& estimate = p.body_estimate;
    const char* posture = estimate.posture == PresenterPosture::Standing   ? "Standing"
                          : estimate.posture == PresenterPosture::Seated   ? "Seated"
                          : estimate.posture == PresenterPosture::Crouched ? "Crouched"
                                                                           : "Unknown";
    const char* source = estimate.scale_source == PresenterScaleSource::Shoulders ? "Shoulders"
                         : estimate.scale_source == PresenterScaleSource::Torso   ? "Torso"
                                                                                  : "None";
    out << ',' << posture << ',' << estimate.posture_measured << ',' << number(estimate.knee_drop) << ','
        << estimate.scale_valid << ',' << number(estimate.scale_px) << ',' << source << ','
        << number(estimate.scale_age_ms) << ',' << number(estimate.apparent_extent);

    const auto& replay = sample.crop_replay;
    const char* preset = replay.framing_preset == FramingPreset::Tight      ? "Tight"
                         : replay.framing_preset == FramingPreset::Headroom ? "Headroom"
                         : replay.framing_preset == FramingPreset::FullBody ? "FullBody"
                                                                            : "Balanced";
    const char* method = p.pose_anchor.method == PoseAnchorMethod::FaceAndShoulders         ? "FaceAndShoulders"
                         : p.pose_anchor.method == PoseAnchorMethod::FaceOnly               ? "FaceOnly"
                         : p.pose_anchor.method == PoseAnchorMethod::ShouldersEstimatedHead ? "ShouldersEstimatedHead"
                         : p.pose_anchor.method == PoseAnchorMethod::PoseBoxFallback        ? "PoseBoxFallback"
                                                                                            : "TrackBoxFallback";
    out << std::defaultfloat;
    const auto exact = [&](auto value) {
        using Value = decltype(value);
        out << ',' << std::setprecision(std::numeric_limits<Value>::max_digits10)
            << (std::isfinite(value) ? value : Value{0});
    };
    const auto rect = [&](const Rect& r) {
        exact(r.x);
        exact(r.y);
        exact(r.width);
        exact(r.height);
    };
    out << ',' << replay.crop_update_sequence << ',' << replay.had_crop;
    exact(replay.tick_seconds);
    out << ',' << preset;
    exact(replay.min_zoom);
    exact(replay.max_zoom);
    exact(replay.dead_zone);
    exact(replay.tracking_speed);
    rect(p.subject_box);
    out << ',' << p.pose_anchor.valid << ',' << method;
    exact(p.pose_anchor.anchor_x);
    exact(p.pose_anchor.anchor_y);
    exact(p.pose_anchor.estimated_head_top);
    exact(p.pose_anchor.shoulder_width);
    rect(replay.prev_current);
    rect(replay.prev_target);
    const auto& steady = replay.steady;
    out << ',' << steady.has_key;
    exact(steady.key);
    out << ',' << steady.has_offsets;
    exact(steady.offset_x);
    exact(steady.shoulder_ratio);
    exact(steady.weight);
    exact(steady.since);
    out << ',' << steady.has_held;
    exact(steady.held_width);
    out << ',' << steady.front_seen;

    return out.str();
}

const std::string& runtime_observation_csv_header() {
    static const std::string header =
        "schema_version,session_id,sample_sequence,observation_timestamp_ns,source_timestamp_available,"
        "source_frame_timestamp_ns,source_frame_sequence,source_timestamp_discontinuity_count,pipeline_generation,"
        "source_width,source_height,detector_interval_configured_ms,detector_interval_effective_ms,capture_fps,"
        "detector_submit_fps,capture_skip_fps,capture_total,detector_submit_total,capture_skip_total,capture_ms_avg,"
        "detector_inference_last_ms,detector_inference_smoothed_ms,detection_result_latency_last_ms,"
        "detection_result_latency_avg_ms,detection_age_ms,detection_count,detection_result_consumed,"
        "captured_frame_available,detector_frame_pending,detector_worker_busy,tracker_state,active_track_count,"
        "lost_track_count,presenter_track_id,presenter_x,presenter_y,presenter_width,presenter_height,active_track_ids,"
        "active_track_ids_truncated,lost_track_ids,lost_track_ids_truncated,subject_lock_mode,locked_track_ids,"
        "locked_track_ids_truncated,subject_lock_lost,ignored_detection_count,reacquisition_state,"
        "reacquisition_reason,reacquisition_burst_interval_ms,inference_budget_limited,"
        "reacquisition_last_duration_ms,reacquisition_success_total,reacquisition_failure_total,"
        "low_confidence_candidate_count,low_confidence_match_count,occlusion_hold_active,occlusion_hold_age_ms,"
        "recently_lost_recovery_active,locked_subject_reacquired,pose_enabled,pose_state,pose_reason,pose_track_id,"
        "pose_interval_configured_ms,pose_interval_effective_ms,pose_inference_last_ms,pose_inference_smoothed_ms,"
        "pose_result_age_ms,pose_acquisition_count,pose_hold_age_ms,pose_anchor_method,current_crop_x,current_crop_y,"
        "current_crop_width,current_crop_height,target_crop_x,target_crop_y,target_crop_width,target_crop_height,"
        "observation_enqueued_total,observation_written_total,observation_dropped_total,observation_error_total";
    return header;
}

const std::string& runtime_observation_completion_header() {
    static const std::string header =
        "schema_version,session_id,final_enqueued_total,final_written_total,final_dropped_total,final_error_total,"
        "final_sample_sequence";
    return header;
}

void append_runtime_observation_identity_id(RuntimeObservationIdList& list, int id) noexcept {
    if (list.count < list.values.size())
        list.values[list.count++] = id;
    else
        list.truncated = true;
}

RuntimeObservationLockState capture_runtime_observation_lock(const SubjectLockState& state) noexcept {
    RuntimeObservationLockState recorded;
    for (int id : state.locked_track_ids)
        append_runtime_observation_identity_id(recorded.ids, id);
    recorded.lost = state.locked_subject_lost;
    recorded.lost_since_ns = state.lost_since_ns;
    recorded.suppressed = state.auto_lock_suppressed_until_empty;
    recorded.ignored = state.ignored_detection_count;
    return recorded;
}

const std::string& identity_state_csv_header() {
    static const std::string header = [] {
        std::string fields =
            "schema_version,session_id,sample_sequence,observation_timestamp_ns,"
            "tracking_algorithm,tracking_mode,subject_lock_mode,tracker_reset_count,lock_external_change_count,"
            "pre_lock_ids,pre_lock_lost,pre_lock_lost_since_ns,pre_lock_suppressed,pre_lock_ignored,"
            "call_sequence,call_kind,call_now_ns,call_capture_ns,call_auto_release_ms";
        const ByteTrackConfig config;
        visit_identity_config(config, [&](const char* name, auto) { fields += std::string(",cfg_") + name; });
        fields += ",call_detection_count,call_detections_truncated,call_detections,"
                  "opt_allow_new_tracks,opt_locked_ids,track_count,tracks_truncated,tracks,returned_ids,"
                  "lock_ids,lock_lost,lock_lost_since_ns,lock_suppressed,lock_ignored,"
                  "lock_released,lock_released_ids,lock_release_lost_ms,"
                  "diag_low_confidence_matched_updates,diag_active_low_confidence_matched_updates,"
                  "diag_locked_low_confidence_matched_updates,diag_low_confidence_candidates,"
                  "diag_occlusion_hold_active,diag_occlusion_hold_age_ms,diag_locked_subject_reacquired,"
                  "diag_recently_lost_track_recovery_active,presenter_track_id,"
                  "prev_call_sequence,prev_call_kind,prev_call_tracking_mode,prev_call_subject_lock_mode,"
                  "prev_call_reset_count,prev_call_lock_external_change_count,prev_call_now_ns,"
                  "prev_call_capture_ns,prev_call_auto_release_ms";
        visit_identity_config(config, [&](const char* name, auto) { fields += std::string(",prev_cfg_") + name; });
        return fields + ",prev_call_detection_count,prev_call_detections_truncated,prev_call_detections";
    }();
    return header;
}

std::string serialize_identity_state_sample(const std::string& session_id, uint64_t sample_sequence,
                                            const RuntimeObservationSample& sample) {
    const RuntimeObservationIdentity& identity = sample.identity;
    const auto& call = identity.call;
    const auto& previous = identity.previous_call;
    const auto& diag = identity.diagnostics;
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<float>::max_digits10);
    const auto number = [](float value) { return std::isfinite(value) ? value : 0.0f; };
    const auto write_box = [&](const Rect& box) {
        out << number(box.x) << ':' << number(box.y) << ':' << number(box.width) << ':' << number(box.height);
    };
    const auto write_lock = [&](const RuntimeObservationLockState& lock) {
        out << ',' << id_list_string(lock.ids) << ',' << lock.lost << ',' << lock.lost_since_ns << ','
            << lock.suppressed << ',' << lock.ignored;
    };
    const auto kind = [](RuntimeObservationCallKind value) {
        switch (value) {
        case RuntimeObservationCallKind::Update:
            return "update";
        case RuntimeObservationCallKind::Predict:
            return "predict";
        default:
            return "none";
        }
    };
    const auto write_inputs = [&](const RuntimeObservationTrackerCall& input) {
        visit_identity_config(input.config, [&](const char*, auto value) {
            using Value = decltype(value);
            if constexpr (std::is_same_v<Value, float>) {
                value = number(value);
            }
            out << ',' << (input.kind == RuntimeObservationCallKind::None ? Value{} : value);
        });
        out << ',' << input.detections.count << ',' << input.detections.truncated << ',';
        for (size_t index = 0; index < input.detections.count; ++index) {
            if (index != 0)
                out << ';';
            const Detection& detection = input.detections.values[index];
            write_box(detection.box);
            out << ':' << number(detection.confidence) << ':' << detection.class_id;
        }
    };

    out << 1 << ',' << csv_string(session_id) << ',' << sample_sequence << ',' << sample.observation_timestamp_ns << ','
        << tracking_algorithm_to_string(identity.algorithm) << ',' << tracking_mode_to_string(call.tracking_mode) << ','
        << subject_lock_mode_to_string(call.lock_mode) << ',' << call.reset_count << ','
        << call.lock_external_change_count;
    write_lock(identity.pre_lock);
    out << ',' << call.sequence << ',' << kind(call.kind) << ',' << call.now_ns << ',' << call.capture_ns << ','
        << call.auto_release_ms;
    write_inputs(call);
    // The schema shares one truncation flag for the recorded tracks and ID lists.
    const bool tracks_truncated = identity.tracks.truncated || identity.pre_lock.ids.truncated ||
                                  identity.option_locked_ids.truncated || identity.returned_ids.truncated ||
                                  identity.lock.ids.truncated || identity.released_ids.truncated;
    out << ',' << identity.allow_new_tracks << ',' << id_list_string(identity.option_locked_ids) << ','
        << identity.tracks.count << ',' << tracks_truncated << ',';
    for (size_t index = 0; index < identity.tracks.count; ++index) {
        if (index != 0)
            out << ';';
        const PersonTrack& track = identity.tracks.values[index];
        out << track.id << ':';
        write_box(track.box);
        out << ':' << number(track.confidence) << ':' << track.last_seen_ns << ':' << track.missed_frames << ':'
            << track.occlusion_hold << ':' << track.occlusion_hold_age_ms << ':' << track.low_confidence_update << ':'
            << track_state_to_string(track.state);
    }
    out << ',' << id_list_string(identity.returned_ids);
    write_lock(identity.lock);
    out << ',' << identity.released << ',' << id_list_string(identity.released_ids) << ',' << identity.release_lost_ms
        << ',' << diag.low_confidence_matched_updates << ',' << diag.active_low_confidence_matched_updates << ','
        << diag.locked_low_confidence_matched_updates << ',' << diag.low_confidence_candidates << ','
        << diag.occlusion_hold_active << ',' << diag.occlusion_hold_age_ms << ',' << diag.locked_subject_reacquired
        << ',' << diag.recently_lost_track_recovery_active << ',' << identity.presenter_track_id;

    const bool has_previous = previous.kind != RuntimeObservationCallKind::None;
    out << ',' << previous.sequence << ',' << kind(previous.kind) << ','
        << (has_previous ? tracking_mode_to_string(previous.tracking_mode) : "") << ','
        << (has_previous ? subject_lock_mode_to_string(previous.lock_mode) : "") << ',' << previous.reset_count << ','
        << previous.lock_external_change_count << ',' << previous.now_ns << ',' << previous.capture_ns << ','
        << previous.auto_release_ms;
    write_inputs(previous);
    return out.str();
}

std::string serialize_runtime_observation_sample(const std::string& session_id, uint64_t sample_sequence,
                                                 const RuntimeObservationSample& sample,
                                                 const RuntimeObservationCounters& counters) {
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream << std::setprecision(std::numeric_limits<double>::max_digits10);
    const auto boolean = [](bool value) { return value ? 1 : 0; };
    stream << runtime_observation_schema_version << ',' << csv_string(session_id) << ',' << sample_sequence << ','
           << sample.observation_timestamp_ns << ',' << boolean(sample.source_frame.available) << ','
           << sample.source_frame.timestamp_ns << ',' << sample.source_frame.sequence << ','
           << sample.source_frame.discontinuity_count << ',' << sample.pipeline_generation << ',' << sample.source_width
           << ',' << sample.source_height << ',' << sample.detector_interval_configured_ms << ','
           << sample.detector_interval_effective_ms << ',' << sample.capture_fps << ',' << sample.detector_submit_fps
           << ',' << sample.capture_skip_fps << ',' << sample.capture_total << ',' << sample.detector_submit_total
           << ',' << sample.capture_skip_total << ',' << sample.capture_ms_avg << ','
           << sample.detector_inference_last_ms << ',' << sample.detector_inference_smoothed_ms << ','
           << sample.detection_result_latency_last_ms << ',' << sample.detection_result_latency_avg_ms << ','
           << sample.detection_age_ms << ',' << sample.detection_count << ','
           << boolean(sample.detection_result_consumed) << ',' << boolean(sample.captured_frame_available) << ','
           << boolean(sample.detector_frame_pending) << ',' << boolean(sample.detector_worker_busy) << ','
           << csv_string(observation_text_string(sample.tracker_state)) << ',' << sample.active_track_count << ','
           << sample.lost_track_count << ',' << sample.presenter_track_id << ',' << sample.presenter_box.x << ','
           << sample.presenter_box.y << ',' << sample.presenter_box.width << ',' << sample.presenter_box.height << ','
           << csv_string(id_list_string(sample.active_track_ids)) << ',' << boolean(sample.active_track_ids.truncated)
           << ',' << csv_string(id_list_string(sample.lost_track_ids)) << ','
           << boolean(sample.lost_track_ids.truncated) << ','
           << csv_string(observation_text_string(sample.subject_lock_mode)) << ','
           << csv_string(id_list_string(sample.locked_track_ids)) << ',' << boolean(sample.locked_track_ids.truncated)
           << ',' << boolean(sample.subject_lock_lost) << ',' << sample.ignored_detection_count << ','
           << csv_string(observation_text_string(sample.reacquisition_state)) << ','
           << csv_string(observation_text_string(sample.reacquisition_reason)) << ','
           << sample.reacquisition_burst_interval_ms << ',' << boolean(sample.inference_budget_limited) << ','
           << sample.reacquisition_last_duration_ms << ',' << sample.reacquisition_success_total << ','
           << sample.reacquisition_failure_total << ',' << sample.low_confidence_candidate_count << ','
           << sample.low_confidence_match_count << ',' << boolean(sample.occlusion_hold_active) << ','
           << sample.occlusion_hold_age_ms << ',' << boolean(sample.recently_lost_recovery_active) << ','
           << boolean(sample.locked_subject_reacquired) << ',' << boolean(sample.pose_enabled) << ','
           << csv_string(observation_text_string(sample.pose_state)) << ','
           << csv_string(observation_text_string(sample.pose_reason)) << ',' << sample.pose_track_id << ','
           << sample.pose_interval_configured_ms << ',' << sample.pose_interval_effective_ms << ','
           << sample.pose_inference_last_ms << ',' << sample.pose_inference_smoothed_ms << ','
           << sample.pose_result_age_ms << ',' << sample.pose_acquisition_count << ',' << sample.pose_hold_age_ms << ','
           << csv_string(observation_text_string(sample.pose_anchor_method)) << ',' << sample.current_crop.x << ','
           << sample.current_crop.y << ',' << sample.current_crop.width << ',' << sample.current_crop.height << ','
           << sample.target_crop.x << ',' << sample.target_crop.y << ',' << sample.target_crop.width << ','
           << sample.target_crop.height << ',' << counters.enqueued << ',' << counters.written << ','
           << counters.dropped << ',' << counters.errors;
    return stream.str();
}

std::string serialize_runtime_observation_completion(const std::string& session_id,
                                                     const RuntimeObservationCounters& counters,
                                                     uint64_t final_sample_sequence) {
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream << runtime_observation_schema_version << ',' << csv_string(session_id) << ',' << counters.enqueued << ','
           << counters.written << ',' << counters.dropped << ',' << counters.errors << ',' << final_sample_sequence;
    return stream.str();
}

RuntimeObservation::RuntimeObservation(RuntimeObservationConfig config, std::unique_ptr<RuntimeObservationSink> sink,
                                       std::string session_id, RuntimeObservationErrorReporter error_reporter)
    : config_(std::move(config)), sink_(std::move(sink)), session_id_(std::move(session_id)),
      error_reporter_(std::move(error_reporter)), queue_(config_.queue_capacity) {
    writer_thread_ = std::thread(&RuntimeObservation::writer_loop, this);
}

RuntimeObservation::~RuntimeObservation() { shutdown(); }

bool RuntimeObservation::try_submit(const RuntimeObservationSample& sample) {
    if (!active_.load(std::memory_order_acquire))
        return false;
    std::unique_lock<std::mutex> lock(queue_mutex_, std::try_to_lock);
    if (!lock.owns_lock()) {
        if (!active_.load(std::memory_order_acquire))
            return false;
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (!active_.load(std::memory_order_acquire))
        return false;
    if (queue_size_ == queue_.size()) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    const size_t tail = (queue_head_ + queue_size_) % queue_.size();
    queue_[tail] = sample;
    ++queue_size_;
    enqueued_.fetch_add(1, std::memory_order_relaxed);
    lock.unlock();
    queue_cv_.notify_one();
    return true;
}

void RuntimeObservation::record_drop() noexcept {
    if (active_.load(std::memory_order_acquire))
        dropped_.fetch_add(1, std::memory_order_relaxed);
}

void RuntimeObservation::record_source_frame(uint64_t timestamp_ns) {
    if (!active_.load(std::memory_order_acquire))
        return;
    source_snapshot_version_.fetch_add(1, std::memory_order_acq_rel);
    const uint64_t previous = source_timestamp_ns_.load(std::memory_order_relaxed);
    const uint64_t sequence = source_sequence_.load(std::memory_order_relaxed) + 1;
    source_timestamp_ns_.store(timestamp_ns, std::memory_order_relaxed);
    if (sequence > 1 && timestamp_ns < previous)
        source_discontinuities_.fetch_add(1, std::memory_order_relaxed);
    source_sequence_.store(sequence, std::memory_order_relaxed);
    source_snapshot_version_.fetch_add(1, std::memory_order_release);
}

bool RuntimeObservation::try_source_frame_snapshot(RuntimeObservationSourceFrame& snapshot) const noexcept {
    const uint64_t initial_version = source_snapshot_version_.load(std::memory_order_acquire);
    if ((initial_version & 1U) != 0)
        return false;
    snapshot.timestamp_ns = source_timestamp_ns_.load(std::memory_order_relaxed);
    snapshot.sequence = source_sequence_.load(std::memory_order_relaxed);
    snapshot.discontinuity_count = source_discontinuities_.load(std::memory_order_relaxed);
    const uint64_t final_version = source_snapshot_version_.load(std::memory_order_acquire);
    if (initial_version != final_version || (final_version & 1U) != 0)
        return false;
    snapshot.available = snapshot.sequence != 0;
    return true;
}

RuntimeObservationCounters RuntimeObservation::counters() const {
    return {enqueued_.load(std::memory_order_relaxed), written_.load(std::memory_order_relaxed),
            dropped_.load(std::memory_order_relaxed), errors_.load(std::memory_order_relaxed)};
}

void RuntimeObservation::shutdown() {
    active_.store(false, std::memory_order_release);
    if (!writer_thread_.joinable())
        return;
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        stop_ = true;
    }
    queue_cv_.notify_one();
    writer_thread_.join();
}

void RuntimeObservation::report_writer_error(const char* detail) noexcept {
    errors_.fetch_add(1, std::memory_order_relaxed);
    active_.store(false, std::memory_order_release);
    try {
        if (error_reporter_)
            error_reporter_(detail);
    } catch (...) {
        // Reporting is optional and must not terminate the writer or double-count the writer fault.
    }
}

void RuntimeObservation::writer_loop() noexcept {
    try {
        writer_loop_impl();
    } catch (const std::exception&) {
        report_writer_error("Runtime observation writer encountered a standard exception; observation is disabled.");
    } catch (...) {
        report_writer_error("Runtime observation writer encountered an unknown exception; observation is disabled.");
    }
}

void RuntimeObservation::writer_loop_impl() {
    bool sidecar_active = sink_->presenter_sidecar_enabled();
    bool identity_active = sink_->identity_sidecar_enabled();
    const auto attempt_sidecar = [&](bool& enabled, const char* warning, const auto& action) {
        if (!enabled) {
            return;
        }
        try {
            if (action()) {
                return;
            }
        } catch (...) {
            // Diagnostic failures never enter the canonical v1 fault path.
        }
        enabled = false;
        try {
            if (error_reporter_) {
                error_reporter_(warning);
            }
        } catch (...) {
            // Optional warning delivery cannot affect canonical publication.
        }
    };
    const auto sidecar_attempt = [&](const auto& action) {
        attempt_sidecar(sidecar_active, "Presenter state sidecar failed; canonical runtime observation continues.",
                        action);
    };
    const auto identity_attempt = [&](const auto& action) {
        attempt_sidecar(identity_active, "Identity state sidecar failed; canonical runtime observation continues.",
                        action);
    };
    sidecar_attempt([&] {
        return sink_->open_presenter_sidecar() && sink_->write_presenter_sidecar(presenter_state_csv_header() + "\n");
    });
    identity_attempt([&] {
        return sink_->open_identity_sidecar() && sink_->write_identity_sidecar(identity_state_csv_header() + "\n");
    });
    const auto batch_storage = std::make_unique<std::array<RuntimeObservationSample, 64>>();
    auto& batch = *batch_storage;
    for (;;) {
        size_t batch_size = 0;
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            queue_cv_.wait(lock, [this] { return stop_ || queue_size_ != 0; });
            batch_size = std::min(queue_size_, batch.size());
            for (size_t index = 0; index < batch_size; ++index) {
                batch[index] = std::move(queue_[queue_head_]);
                queue_head_ = (queue_head_ + 1) % queue_.size();
                --queue_size_;
            }
            if (batch_size == 0 && stop_)
                break;
        }

        const uint64_t written_before_batch = written_.load(std::memory_order_relaxed);
        const uint64_t enqueued = enqueued_.load(std::memory_order_relaxed);
        const uint64_t dropped = dropped_.load(std::memory_order_relaxed);
        const uint64_t errors = errors_.load(std::memory_order_relaxed);
        std::string serialized_batch;
        for (size_t index = 0; index < batch_size; ++index) {
            const uint64_t sequence = written_before_batch + index + 1;
            const RuntimeObservationCounters snapshot{enqueued, sequence, dropped, errors};
            serialized_batch +=
                serialize_runtime_observation_sample(session_id_, sequence, batch[index], snapshot) + "\n";
        }
        if (!sink_->write(serialized_batch)) {
            report_writer_error("Runtime observation writer failed; further observation is disabled.");
            return;
        }
        written_.store(written_before_batch + batch_size, std::memory_order_relaxed);
        sidecar_attempt([&] {
            std::string sidecar_batch;
            for (size_t index = 0; index < batch_size; ++index) {
                const uint64_t sidecar_sequence = written_before_batch + index + 1;
                sidecar_batch += serialize_presenter_state_sample(session_id_, sidecar_sequence, batch[index]) + "\n";
            }
            return sink_->write_presenter_sidecar(sidecar_batch);
        });
        identity_attempt([&] {
            std::string identity_batch;
            for (size_t index = 0; index < batch_size; ++index) {
                identity_batch +=
                    serialize_identity_state_sample(session_id_, written_before_batch + index + 1, batch[index]) + "\n";
            }
            return sink_->write_identity_sidecar(identity_batch);
        });
    }
    if (!sink_->flush()) {
        report_writer_error("Runtime observation final flush failed; plugin behavior is unaffected.");
        return;
    }
    if (!sink_->close_data()) {
        report_writer_error("Runtime observation data finalization failed; plugin behavior is unaffected.");
        return;
    }

    sidecar_attempt([&] { return sink_->flush_presenter_sidecar() && sink_->close_presenter_sidecar(); });
    sidecar_attempt([&] { return sink_->publish_presenter_sidecar(); });
    identity_attempt([&] { return sink_->flush_identity_sidecar() && sink_->close_identity_sidecar(); });
    identity_attempt([&] { return sink_->publish_identity_sidecar(); });

    const RuntimeObservationCounters final_counters = counters();
    if (final_counters.errors != 0 || final_counters.written == 0 ||
        final_counters.enqueued != final_counters.written) {
        report_writer_error("Runtime observation bounded drain was incomplete; canonical output was not published.");
        return;
    }
    const std::string completion =
        runtime_observation_completion_header() + "\n" +
        serialize_runtime_observation_completion(session_id_, final_counters, final_counters.written) + "\n";
    if (!sink_->publish_completion(completion)) {
        report_writer_error("Runtime observation completion proof could not be published; canonical output is absent.");
        return;
    }
    if (!sink_->publish_canonical()) {
        report_writer_error("Runtime observation canonical CSV could not be published; partial output was retained.");
        return;
    }
}

bool try_collect_runtime_observation_snapshots(RuntimeObservation* observation, RuntimeObservationSample& sample,
                                               const RuntimeObservationSnapshotSource* sources,
                                               size_t source_count) noexcept {
    if (observation == nullptr || !observation->active() || (source_count != 0 && sources == nullptr))
        return false;
    for (size_t index = 0; index < source_count; ++index) {
        const RuntimeObservationSnapshotSource& source = sources[index];
        if (source.mutex == nullptr || source.copy == nullptr) {
            observation->record_drop();
            return false;
        }
        if (!source.mutex->try_lock()) {
            observation->record_drop();
            return false;
        }
        source.copy(source.context, sample);
        source.mutex->unlock();
    }
    return true;
}

bool try_begin_runtime_observation_sample(RuntimeObservation* observation, RuntimeObservationSample& sample) noexcept {
    if (observation == nullptr || !observation->active())
        return false;
    if (observation->try_source_frame_snapshot(sample.source_frame))
        return true;
    observation->record_drop();
    return false;
}

std::unique_ptr<RuntimeObservation> create_runtime_observation(const RuntimeObservationConfig& config,
                                                               std::string& warning,
                                                               RuntimeObservationErrorReporter error_reporter,
                                                               RuntimeObservationSinkFactory sink_factory) {
    warning.clear();
    if (!config.enabled)
        return nullptr;
    if (config.queue_capacity < runtime_observation_min_queue_capacity ||
        config.queue_capacity > runtime_observation_max_queue_capacity) {
        warning = "Runtime observation queue capacity is outside the supported range; observation is disabled.";
        return nullptr;
    }

    try {
        std::string session_id;
        std::unique_ptr<RuntimeObservationSink> sink =
            sink_factory ? sink_factory(config, session_id, warning) : create_file_sink(config, session_id, warning);
        if (!sink)
            return nullptr;
        if (session_id.empty())
            session_id = "obs-runtime-test-session";
        if (!sink->write(runtime_observation_csv_header() + "\n")) {
            warning = "The runtime observation CSV header could not be written; observation is disabled.";
            return nullptr;
        }
        return std::unique_ptr<RuntimeObservation>(
            new RuntimeObservation(config, std::move(sink), std::move(session_id), std::move(error_reporter)));
    } catch (...) {
        warning = "The runtime observation writer thread could not start; observation is disabled.";
        return nullptr;
    }
}

} // namespace autoframing
