#pragma once

#include "framing_control.hpp"
#include "geometry.hpp"
#include "processing_presentation.hpp"
#include "reacquisition.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace autoframing {

inline constexpr int runtime_status_schema_version = 1;

enum class RuntimeStatus { Disabled, Running, Starting, NoFrameYet, DetectorUnavailable, ModelMissing, Error, Fault };
enum class TrackerRuntimeState { Detecting, Predicting, PredictionGuarded };

inline constexpr std::string_view waiting_for_captured_frame_detail = "Waiting for captured source video frame.";

struct TickWaitingStatus {
    bool shown = false;
    bool replaced_running = false;
    std::string running_detail;
};

inline void show_tick_waiting_status(RuntimeStatus& status, std::string& detail, TickWaitingStatus& tick) {
    if (status != RuntimeStatus::NoFrameYet || detail != waiting_for_captured_frame_detail) {
        tick.replaced_running = status == RuntimeStatus::Running;
        tick.running_detail = tick.replaced_running ? detail : std::string{};
    }
    status = RuntimeStatus::NoFrameYet;
    detail = waiting_for_captured_frame_detail;
    tick.shown = true;
}

inline void clear_tick_waiting_status(RuntimeStatus& status, std::string& detail, TickWaitingStatus& tick) {
    if (tick.replaced_running && status == RuntimeStatus::NoFrameYet && detail == waiting_for_captured_frame_detail) {
        status = RuntimeStatus::Running;
        detail = tick.running_detail;
    }
    tick = {};
}

struct RuntimeStatusSnapshot {
    std::string plugin_version;
    std::string source_name;
    std::string filter_name;
    uint64_t timestamp_ns = 0;
    bool filter_enabled = false;
    bool auto_framing_enabled = false;
    RuntimeStatus status = RuntimeStatus::NoFrameYet;
    FramingState operator_state = FramingState::Tracking;
    std::string status_text;
    DetectorBackend backend = DetectorBackend::Mock;
    DirectMlFallbackReason fallback = DirectMlFallbackReason::None;
    std::string gpu_name;
    size_t candidate_count = 0;
    uint64_t last_consumed_ns = 0;
    uint64_t last_confirmation_ns = 0;
    double inference_ms = 0;
    uint32_t interval_ms = 0;
    uint64_t results_total = 0;
    uint64_t confirmed_results_total = 0;
    size_t active_tracks = 0;
    size_t lost_tracks = 0;
    TrackerRuntimeState tracker_state = TrackerRuntimeState::Predicting;
    ReacquisitionState reacquisition_state = ReacquisitionState::Stable;
    SubjectLockMode subject_lock = SubjectLockMode::Off;
    bool subject_locked = false;
    Rect crop;
    uint32_t source_width = 0;
    uint32_t source_height = 0;
};

struct RuntimeStatusFields {
    std::string_view plugin_version;
    std::string_view source_name;
    std::string_view filter_name;
    uint64_t timestamp_ns;
    bool filter_enabled;
    bool auto_framing_enabled;
    std::string_view status;
    std::string_view status_text;
    std::string_view operator_state;
    struct {
        std::string_view choice;
        std::string_view provider;
        std::string_view fallback;
        std::string_view gpu_name;
    } processing;
    struct {
        bool detected;
        size_t candidate_count;
        std::optional<double> age_ms;
        std::optional<double> high_confidence_age_ms;
        double inference_ms;
        uint32_t interval_ms;
        uint64_t results_total;
        uint64_t confirmed_results_total;
    } detection;
    struct {
        size_t active_tracks;
        size_t lost_tracks;
        std::string_view tracker_state;
        std::string_view reacquisition_state;
        std::string_view subject_lock;
        bool subject_locked;
    } tracking;
    Rect crop;
    struct {
        uint32_t width;
        uint32_t height;
    } source;
};

inline std::string_view runtime_status_token(RuntimeStatus status) {
    switch (status) {
    case RuntimeStatus::Disabled:
        return "disabled";
    case RuntimeStatus::Running:
        return "running";
    case RuntimeStatus::Starting:
        return "starting";
    case RuntimeStatus::NoFrameYet:
        return "no_frame_yet";
    case RuntimeStatus::DetectorUnavailable:
        return "detector_unavailable";
    case RuntimeStatus::ModelMissing:
        return "model_missing";
    case RuntimeStatus::Error:
        return "error";
    case RuntimeStatus::Fault:
        return "fault";
    }
    return "error";
}

inline std::string_view runtime_operator_token(FramingState state) {
    switch (visible_framing_state(state)) {
    case FramingState::Paused:
        return "paused";
    case FramingState::Wide:
        return "wide";
    default:
        return "tracking";
    }
}

inline std::string_view runtime_tracker_token(TrackerRuntimeState state) {
    switch (state) {
    case TrackerRuntimeState::Detecting:
        return "detecting";
    case TrackerRuntimeState::Predicting:
        return "predicting";
    case TrackerRuntimeState::PredictionGuarded:
        return "prediction_guarded";
    }
    return "predicting";
}

inline std::string_view runtime_reacquisition_token(ReacquisitionState state) {
    switch (state) {
    case ReacquisitionState::Stable:
        return "stable";
    case ReacquisitionState::Uncertain:
        return "uncertain";
    case ReacquisitionState::Reacquiring:
        return "reacquiring";
    case ReacquisitionState::OcclusionHold:
        return "occlusion_hold";
    }
    return "stable";
}

inline std::string_view runtime_subject_lock_token(SubjectLockMode mode) {
    switch (mode) {
    case SubjectLockMode::Off:
        return "off";
    case SubjectLockMode::AutoLockFirstSubject:
        return "auto_lock_first_subject";
    case SubjectLockMode::Manual:
        return "manual";
    }
    return "off";
}

inline std::string_view runtime_status_public_text(std::string_view text, std::string_view replacement = "") {
    // Diagnostic text can include a model path.
    if (text.find_first_of("/\\") != std::string_view::npos || (text.size() >= 2 && text[1] == ':'))
        return replacement;
    for (size_t dot = text.find('.'); dot != std::string_view::npos; dot = text.find('.', dot + 1)) {
        const auto extension = text.substr(dot, 5);
        if (extension.size() == 5 && (extension[1] == 'o' || extension[1] == 'O') &&
            (extension[2] == 'n' || extension[2] == 'N') && (extension[3] == 'n' || extension[3] == 'N') &&
            (extension[4] == 'x' || extension[4] == 'X'))
            return replacement;
    }
    return text;
}

inline std::optional<double> runtime_status_age_ms(uint64_t now_ns, uint64_t earlier_ns) {
    if (earlier_ns == 0)
        return std::nullopt;
    return static_cast<double>(now_ns >= earlier_ns ? now_ns - earlier_ns : 0) / 1000000.0;
}

// The response's string views borrow from the supplied snapshot.
inline RuntimeStatusFields runtime_status_fields(const RuntimeStatusSnapshot& s) {
    const auto age = runtime_status_age_ms(s.timestamp_ns, s.last_consumed_ns);
    const auto confirmation_age = runtime_status_age_ms(s.timestamp_ns, s.last_confirmation_ns);
    const bool detected = s.status == RuntimeStatus::Running && confirmation_age &&
                          *confirmation_age <= stale_detection_age_threshold_ms(s.interval_ms);
    std::string_view choice = "mock";
    std::string_view provider = "none";
    std::string_view fallback = "none";
    switch (s.backend) {
    case DetectorBackend::Mock:
        break;
    case DetectorBackend::OnnxRuntimeCpu:
        choice = provider = "cpu";
        break;
    case DetectorBackend::OnnxRuntimeDirectMl:
        choice = "gpu";
        provider = "directml";
        break;
    }
    switch (s.fallback) {
    case DirectMlFallbackReason::None:
        break;
    case DirectMlFallbackReason::InitializationFailed:
        provider = "cpu";
        fallback = "start_failure";
        break;
    case DirectMlFallbackReason::RepeatedInferenceFailures:
        provider = "cpu";
        fallback = "repeated_failures";
        break;
    }
    // CropController publishes source-pixel coordinates.
    const bool source_size_known = s.source_width >= 2 && s.source_height >= 2;
    Rect crop{0, 0, 1, 1};
    if (source_size_known) {
        const auto width = static_cast<float>(s.source_width);
        const auto height = static_cast<float>(s.source_height);
        crop = {s.crop.x / width, s.crop.y / height, s.crop.width / width, s.crop.height / height};
    }
    return {
        runtime_status_public_text(s.plugin_version),
        s.source_name,
        s.filter_name,
        s.timestamp_ns,
        s.filter_enabled,
        s.auto_framing_enabled,
        runtime_status_token(s.status),
        runtime_status_public_text(s.status_text, "See Runtime Statistics in OBS for details."),
        runtime_operator_token(s.operator_state),
        {choice, provider, fallback, runtime_status_public_text(s.gpu_name)},
        {detected, s.candidate_count, age, confirmation_age, s.inference_ms, s.interval_ms, s.results_total,
         s.confirmed_results_total},
        {s.active_tracks, s.lost_tracks, runtime_tracker_token(s.tracker_state),
         runtime_reacquisition_token(s.reacquisition_state), runtime_subject_lock_token(s.subject_lock),
         s.subject_locked},
        crop,
        {source_size_known ? s.source_width : 0, source_size_known ? s.source_height : 0},
    };
}

enum class RuntimeStatusError {
    None,
    MissingSourceName,
    SourceNotFound,
    FilterNotFound,
    AmbiguousFilter,
    NotAutoFramingFilter,
    FilterNotReady,
    ShuttingDown,
};

struct RuntimeStatusErrorFields {
    std::string_view error;
    std::string_view message;
    std::vector<std::string_view> filters;
};

inline RuntimeStatusErrorFields runtime_status_error_fields(RuntimeStatusError error,
                                                            const std::vector<std::string>& names = {}) {
    switch (error) {
    case RuntimeStatusError::MissingSourceName:
        return {"missing_source_name", "A non-empty source_name string is required.", {}};
    case RuntimeStatusError::SourceNotFound:
        return {"source_not_found", "No OBS source has the requested name.", {}};
    case RuntimeStatusError::FilterNotFound:
        return {"filter_not_found", "No filter matches the request on this source.", {}};
    case RuntimeStatusError::AmbiguousFilter: {
        RuntimeStatusErrorFields result{
            "ambiguous_filter", "More than one Auto Framing filter exists. Specify filter_name.", {}};
        for (const auto& name : names)
            result.filters.push_back(name);
        return result;
    }
    case RuntimeStatusError::NotAutoFramingFilter:
        return {"not_auto_framing_filter", "The named filter is not an Auto Framing filter.", {}};
    case RuntimeStatusError::ShuttingDown:
        return {"shutting_down", "The Auto Framing module is shutting down.", {}};
    case RuntimeStatusError::None:
    case RuntimeStatusError::FilterNotReady:
        break;
    }
    return {"filter_not_ready", "The Auto Framing filter runtime status is unavailable.", {}};
}

inline RuntimeStatusError validate_runtime_status_parameters(std::string_view source_name,
                                                             std::optional<std::string_view> filter_name) {
    if (source_name.empty())
        return RuntimeStatusError::MissingSourceName;
    if (filter_name && filter_name->empty())
        return RuntimeStatusError::FilterNotFound;
    return RuntimeStatusError::None;
}

struct RuntimeStatusFilterEntry {
    std::string name;
    bool is_auto_framing;
};

struct RuntimeStatusFilterSelection {
    RuntimeStatusError error = RuntimeStatusError::FilterNotFound;
    std::vector<std::string> names;
};

inline RuntimeStatusFilterSelection select_runtime_status_filter(const std::vector<RuntimeStatusFilterEntry>& filters,
                                                                 std::optional<std::string_view> name) {
    RuntimeStatusFilterSelection result;
    for (const auto& filter : filters) {
        if (name && filter.name != *name)
            continue;
        if (filter.is_auto_framing)
            result.names.push_back(filter.name);
        else if (name)
            return {RuntimeStatusError::NotAutoFramingFilter, {}};
    }
    if (result.names.size() == 1)
        result.error = RuntimeStatusError::None;
    else if (result.names.size() > 1)
        result.error = RuntimeStatusError::AmbiguousFilter;
    return result;
}

} // namespace autoframing
