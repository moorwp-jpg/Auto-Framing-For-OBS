#include "runtime_status.hpp"

#include <cstdlib>
#include <iostream>
#include <utility>

using namespace autoframing;

namespace {

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void test_tick_waiting_status() {
    RuntimeStatus status = RuntimeStatus::Running;
    std::string detail = "D1";
    TickWaitingStatus tick;

    show_tick_waiting_status(status, detail, tick);
    check(status == RuntimeStatus::NoFrameYet && detail == waiting_for_captured_frame_detail && tick.shown,
          "the tick publishes the captured-frame waiting status");
    clear_tick_waiting_status(status, detail, tick);
    check(status == RuntimeStatus::Running && detail == "D1", "clearing waiting restores the running detail");
    check(!tick.shown && !tick.replaced_running && tick.running_detail.empty(), "clearing resets the tick state");

    clear_tick_waiting_status(status, detail, tick);
    check(status == RuntimeStatus::Running && detail == "D1", "clearing a default tick preserves the running status");

    show_tick_waiting_status(status, detail, tick);
    show_tick_waiting_status(status, detail, tick);
    clear_tick_waiting_status(status, detail, tick);
    check(status == RuntimeStatus::Running && detail == "D1", "showing waiting twice preserves the saved detail");

    status = RuntimeStatus::Starting;
    detail = "S";
    show_tick_waiting_status(status, detail, tick);
    clear_tick_waiting_status(status, detail, tick);
    check(status == RuntimeStatus::NoFrameYet && detail == waiting_for_captured_frame_detail,
          "clearing waiting leaves a replaced starting status for the worker");
    check(!tick.shown && !tick.replaced_running && tick.running_detail.empty(),
          "clearing without a running status to restore resets the tick state");

    for (const auto& [new_status, new_detail] : {std::pair{RuntimeStatus::Running, "D2"},
                                                 {RuntimeStatus::Error, "E"},
                                                 {RuntimeStatus::NoFrameYet, "Waiting for source dimensions."}}) {
        status = RuntimeStatus::Running;
        detail = "D1";
        show_tick_waiting_status(status, detail, tick);
        status = new_status;
        detail = new_detail;
        clear_tick_waiting_status(status, detail, tick);
        check(status == new_status && detail == new_detail, "clearing waiting preserves a newer status");
    }
}

void test_tokens() {
    using namespace std::string_view_literals;
    RuntimeStatusSnapshot s;
    for (const auto& [value, token] : {std::pair{RuntimeStatus::Disabled, "disabled"sv},
                                       {RuntimeStatus::Running, "running"sv},
                                       {RuntimeStatus::Starting, "starting"sv},
                                       {RuntimeStatus::NoFrameYet, "no_frame_yet"sv},
                                       {RuntimeStatus::DetectorUnavailable, "detector_unavailable"sv},
                                       {RuntimeStatus::ModelMissing, "model_missing"sv},
                                       {RuntimeStatus::Error, "error"sv},
                                       {RuntimeStatus::Fault, "fault"sv}}) {
        s.status = value;
        check(runtime_status_fields(s).status == token, "runtime status token");
    }
    for (const auto& [value, token] : {std::pair{TrackerRuntimeState::Detecting, "detecting"sv},
                                       {TrackerRuntimeState::Predicting, "predicting"sv},
                                       {TrackerRuntimeState::PredictionGuarded, "prediction_guarded"sv}}) {
        s.tracker_state = value;
        check(runtime_status_fields(s).tracking.tracker_state == token, "tracker state token");
    }
    for (const auto& [value, token] : {std::pair{ReacquisitionState::Stable, "stable"sv},
                                       {ReacquisitionState::Uncertain, "uncertain"sv},
                                       {ReacquisitionState::Reacquiring, "reacquiring"sv},
                                       {ReacquisitionState::OcclusionHold, "occlusion_hold"sv}}) {
        s.reacquisition_state = value;
        check(runtime_status_fields(s).tracking.reacquisition_state == token, "reacquisition state token");
    }
    for (const auto& [value, token] : {std::pair{SubjectLockMode::Off, "off"sv},
                                       {SubjectLockMode::AutoLockFirstSubject, "auto_lock_first_subject"sv},
                                       {SubjectLockMode::Manual, "manual"sv}}) {
        s.subject_lock = value;
        check(runtime_status_fields(s).tracking.subject_lock == token, "subject lock token");
    }

    auto fields = runtime_status_fields(s);
    check(fields.processing.choice == "mock" && fields.processing.provider == "none", "mock processing");
    s.backend = DetectorBackend::OnnxRuntimeCpu;
    fields = runtime_status_fields(s);
    check(fields.processing.choice == "cpu" && fields.processing.provider == "cpu", "CPU processing");
    s.backend = DetectorBackend::OnnxRuntimeDirectMl;
    s.gpu_name = "Example GPU";
    fields = runtime_status_fields(s);
    check(fields.processing.choice == "gpu" && fields.processing.provider == "directml" &&
              fields.processing.fallback == "none" && fields.processing.gpu_name == "Example GPU",
          "GPU processing");
    s.fallback = DirectMlFallbackReason::InitializationFailed;
    fields = runtime_status_fields(s);
    check(fields.processing.choice == "gpu" && fields.processing.provider == "cpu" &&
              fields.processing.fallback == "start_failure",
          "GPU start failure");
    s.fallback = DirectMlFallbackReason::RepeatedInferenceFailures;
    fields = runtime_status_fields(s);
    check(fields.processing.choice == "gpu" && fields.processing.provider == "cpu" &&
              fields.processing.fallback == "repeated_failures",
          "GPU repeated failures");
}

void test_snapshot() {
    RuntimeStatusSnapshot s;
    s.plugin_version = "0.1.2 (Phase 21)";
    s.source_name = "Camera";
    s.filter_name = "Framing";
    s.filter_enabled = true;
    s.auto_framing_enabled = true;
    s.status = RuntimeStatus::Running;
    s.status_text = "Detecting on the CPU.";
    s.timestamp_ns = 1000000000;
    s.interval_ms = 300;
    s.candidate_count = 5;
    s.inference_ms = 12.5;
    s.results_total = 10;
    s.confirmed_results_total = 4;
    s.active_tracks = 2;
    s.lost_tracks = 1;
    s.subject_locked = true;
    s.crop = {200, 100, 400, 200};
    s.source_width = 800;
    s.source_height = 400;

    auto fields = runtime_status_fields(s);
    check(runtime_status_schema_version == 1 && fields.plugin_version == s.plugin_version &&
              fields.source_name == s.source_name && fields.filter_name == s.filter_name &&
              fields.timestamp_ns == s.timestamp_ns && fields.filter_enabled && fields.auto_framing_enabled &&
              fields.status_text == s.status_text,
          "top-level status fields");
    check(fields.crop.x == .25f && fields.crop.y == .25f && fields.crop.width == .5f && fields.crop.height == .5f &&
              fields.source.width == 800 && fields.source.height == 400,
          "pixel crop becomes fractional");
    check(fields.tracking.active_tracks == 2 && fields.tracking.lost_tracks == 1 && fields.tracking.subject_locked,
          "tracking fields");
    check(fields.detection.candidate_count == 5 && fields.detection.inference_ms == 12.5 &&
              fields.detection.interval_ms == 300 && fields.detection.results_total == 10 &&
              fields.detection.confirmed_results_total == 4,
          "detection statistics");
    check(!fields.detection.age_ms && !fields.detection.high_confidence_age_ms && !fields.detection.detected,
          "missing detection times are null");

    s.last_consumed_ns = 900000000;
    s.last_confirmation_ns = 400000000;
    fields = runtime_status_fields(s);
    check(fields.detection.age_ms == 100.0 && fields.detection.high_confidence_age_ms == 600.0 &&
              fields.detection.detected,
          "confirmation at the effective interval boundary");
    --s.last_confirmation_ns;
    check(!runtime_status_fields(s).detection.detected, "stale confirmation");
    s.last_confirmation_ns = s.timestamp_ns;
    check(runtime_status_fields(s).detection.detected, "current confirmation");
    s.status = RuntimeStatus::Disabled;
    check(!runtime_status_fields(s).detection.detected, "confirmation while disabled");
    s.status = RuntimeStatus::Running;
    s.interval_ms = 50;
    s.last_confirmation_ns = 500000000;
    check(runtime_status_fields(s).detection.detected, "confirmation at the minimum timeout boundary");
    --s.last_confirmation_ns;
    check(!runtime_status_fields(s).detection.detected, "past the minimum timeout");
}

void test_optional_detection_ages() {
    RuntimeStatusSnapshot s;
    s.timestamp_ns = 1000000000;

    const auto empty = runtime_status_fields(s).detection;
    check(!empty.age_ms.has_value() && !empty.high_confidence_age_ms.has_value(), "omit both absent ages");

    s.last_consumed_ns = s.timestamp_ns;
    const auto processed = runtime_status_fields(s).detection;
    check(processed.age_ms == 0.0 && !processed.high_confidence_age_ms.has_value(),
          "present zero age and omitted confirmation age");

    s.last_confirmation_ns = s.timestamp_ns - 2000000;
    const auto confirmed = runtime_status_fields(s).detection;
    check(confirmed.age_ms == 0.0 && confirmed.high_confidence_age_ms == 2.0, "both ages are numeric when present");

    s.last_consumed_ns = 0;
    s.last_confirmation_ns = s.timestamp_ns;
    const auto confirmation_only = runtime_status_fields(s).detection;
    check(!confirmation_only.age_ms.has_value() && confirmation_only.high_confidence_age_ms == 0.0,
          "omit result age independently and keep zero confirmation age");
}

void test_parameters_and_errors() {
    using Error = RuntimeStatusError;
    using namespace std::string_view_literals;
    check(validate_runtime_status_parameters("", std::nullopt) == Error::MissingSourceName, "required source name");
    check(validate_runtime_status_parameters("Camera", std::nullopt) == Error::None, "omitted filter name");
    check(validate_runtime_status_parameters("Camera", ""sv) == Error::FilterNotFound, "explicit empty filter name");
    check(validate_runtime_status_parameters("Camera", "Framing"sv) == Error::None, "explicit filter name");

    std::vector<RuntimeStatusFilterEntry> filters{{"Color", false}};
    check(select_runtime_status_filter(filters, std::nullopt).error == Error::FilterNotFound, "zero matches");
    check(select_runtime_status_filter(filters, "Color"sv).error == Error::NotAutoFramingFilter, "wrong filter type");
    check(select_runtime_status_filter(filters, "Missing"sv).error == Error::FilterNotFound, "missing named filter");
    filters.push_back({"Framing", true});
    const auto one = select_runtime_status_filter(filters, std::nullopt);
    check(one.error == Error::None && one.names == std::vector<std::string>{"Framing"}, "single match");
    filters.push_back({"Other", true});
    const auto ambiguous = select_runtime_status_filter(filters, std::nullopt);
    check(ambiguous.error == Error::AmbiguousFilter && ambiguous.names == std::vector<std::string>{"Framing", "Other"},
          "ambiguous match");
    const auto named = select_runtime_status_filter(filters, "Other"sv);
    check(named.error == Error::None && named.names == std::vector<std::string>{"Other"}, "disambiguated match");

    for (const auto& [value, token] : {std::pair{Error::MissingSourceName, "missing_source_name"sv},
                                       {Error::SourceNotFound, "source_not_found"sv},
                                       {Error::FilterNotFound, "filter_not_found"sv},
                                       {Error::AmbiguousFilter, "ambiguous_filter"sv},
                                       {Error::NotAutoFramingFilter, "not_auto_framing_filter"sv},
                                       {Error::FilterNotReady, "filter_not_ready"sv},
                                       {Error::ShuttingDown, "shutting_down"sv}}) {
        const auto fields = runtime_status_error_fields(value, ambiguous.names);
        check(fields.error == token && !fields.message.empty(), "error token and message");
        check(value == Error::AmbiguousFilter ? fields.filters == std::vector<std::string_view>{"Framing", "Other"}
                                              : fields.filters.empty(),
              "filter list appears only for ambiguity");
    }
}

void test_no_paths() {
    RuntimeStatusSnapshot s;
    s.source_name = R"(C:\private\recording.mp4)";
    s.filter_name = "/private/filter";
    s.status_text = "Model missing: secret.ONNX";
    s.gpu_name = R"(C:\private\driver)";
    const auto fields = runtime_status_fields(s);
    check(fields.source_name == s.source_name && fields.filter_name == s.filter_name &&
              fields.status_text == "See Runtime Statistics in OBS for details." && fields.processing.gpu_name.empty(),
          "echo path-like names and redact diagnostic fields");
    const std::vector<std::string> filters{R"(C:\private\name)", "Framing"};
    const auto error = runtime_status_error_fields(RuntimeStatusError::AmbiguousFilter, filters);
    check(error.filters == std::vector<std::string_view>{filters.front(), "Framing"},
          "path-like filter name is echoed");
}

void test_path_like_names() {
    const std::vector<std::string> names{"Cam 1/2", R"(Filter\Wide)", "C: Camera", "Framing.onnx"};
    RuntimeStatusSnapshot s;
    for (const auto& name : names) {
        s.source_name = name;
        s.filter_name = name;
        const auto fields = runtime_status_fields(s);
        check(fields.source_name == name && fields.filter_name == name, "echo path-like source and filter names");
    }

    const auto error = runtime_status_error_fields(RuntimeStatusError::AmbiguousFilter, names);
    const std::vector<std::string_view> expected(names.begin(), names.end());
    check(error.filters == expected, "echo all path-like filter names in order");
}

void test_status_text_path() {
    RuntimeStatusSnapshot s;
    s.status_text = R"(Could not load C:\models\detector.bin)";
    check(runtime_status_fields(s).status_text == "See Runtime Statistics in OBS for details.",
          "replace diagnostic text containing a path");
}

void test_unknown_source_size() {
    RuntimeStatusSnapshot s;
    s.crop = {1, 2, 3, 4};
    for (const auto& [width, height] : {std::pair{0u, 0u}, {1u, 1u}, {1u, 1080u}, {1920u, 1u}}) {
        s.source_width = width;
        s.source_height = height;
        const auto fields = runtime_status_fields(s);
        check(fields.source.width == 0 && fields.source.height == 0, "unknown source is 0 by 0");
        check(fields.crop.x == 0.0f && fields.crop.y == 0.0f && fields.crop.width == 1.0f && fields.crop.height == 1.0f,
              "unknown source uses the full frame");
    }
}

void test_known_source_size() {
    RuntimeStatusSnapshot s;
    for (const auto& [width, height] : {std::pair{2u, 2u}, {1920u, 1080u}}) {
        s.source_width = width;
        s.source_height = height;
        const auto pixel_width = static_cast<float>(width);
        const auto pixel_height = static_cast<float>(height);
        s.crop = {pixel_width * .25f, pixel_height * .5f, pixel_width * .5f, pixel_height * .5f};
        const auto fields = runtime_status_fields(s);
        check(fields.source.width == width && fields.source.height == height, "known source reports pixel dimensions");
        check(fields.crop.x == .25f && fields.crop.y == .5f && fields.crop.width == .5f && fields.crop.height == .5f,
              "known source normalizes the crop");
    }
}

} // namespace

int main() {
    test_tick_waiting_status();
    test_tokens();
    test_snapshot();
    test_optional_detection_ages();
    test_parameters_and_errors();
    test_no_paths();
    test_path_like_names();
    test_status_text_path();
    test_unknown_source_size();
    test_known_source_size();
}
