#include "build_metadata.hpp"
#include "settings.hpp"

#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <tuple>

using namespace autoframing;

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void new_obs_filters_default_to_lock_current_person() {
    require(subject_lock_mode_for_new_filters == SubjectLockMode::AutoLockFirstSubject,
            "new OBS filters default to Lock Current Person");
    require(std::string(subject_lock_mode_to_string(subject_lock_mode_for_new_filters)) == "auto_lock_first_subject",
            "Lock Current Person serializes to auto_lock_first_subject");

    const AutoFramingSettings settings;
    require(settings.subject_lock_mode == SubjectLockMode::Off, "default-constructed settings keep Subject Lock Off");
    require(current_subject_lock_default_revision == 1, "current Subject Lock default revision is 1");
    require(std::string(setting_keys::subject_lock_default_revision) == "subject_lock_default_revision",
            "Subject Lock default revision uses the expected settings key");
}

void legacy_unset_filters_keep_subject_lock_off() {
    require(loaded_filter_keeps_lock_off(false, false), "legacy filters without a saved mode keep Subject Lock Off");
    require(!loaded_filter_keeps_lock_off(false, true), "legacy filters keep their saved mode");
    require(!loaded_filter_keeps_lock_off(true, false), "current filters without a saved mode use the new default");
    require(!loaded_filter_keeps_lock_off(true, true), "current filters keep their saved mode");
}

void detector_backend_parses_directml_and_keeps_cpu_default() {
    const AutoFramingSettings settings = default_settings();
    require(settings.detector_backend == DetectorBackend::OnnxRuntimeCpu, "CPU backend remains the default");
    require(detector_backend_from_string("onnxruntime_cpu") == DetectorBackend::OnnxRuntimeCpu,
            "CPU backend string parses");
    require(detector_backend_from_string("onnxruntime_directml") == DetectorBackend::OnnxRuntimeDirectMl,
            "DirectML backend string parses");
    require(detector_backend_from_string("unknown") == DetectorBackend::Mock,
            "unknown backend parsing keeps existing mock fallback");
}

void model_family_defaults_to_yolox() {
    const AutoFramingSettings settings = default_settings();
    require(settings.model_family == ModelFamily::YoloX, "YOLOX remains the default model family");
    require(std::string(public_default_user_preset_id) == "presenter_smooth",
            "public default preset remains Presenter Smooth");
    require(model_family_from_string("yolox") == ModelFamily::YoloX, "YOLOX family string parses");
    require(model_family_from_string("yolo_experimental") == ModelFamily::YoloExperimental,
            "experimental YOLO family string parses");
    require(model_family_from_string("unknown") == ModelFamily::YoloX, "unknown family falls back to YOLOX");
    require(std::string(model_family_display(ModelFamily::YoloExperimental)) == "YOLO / YOLO26 Experimental",
            "experimental family display is clear");
}

void build_identity_formats_optional_parts() {
    require(format_plugin_build_label("private build", "Phase 16", "d43da82", false) ==
                "private build, Phase 16, commit d43da82",
            "build label includes label, phase and commit in order");
    require(format_plugin_build_label("private build", "Phase 16", "d43da82", true) ==
                "private build, Phase 16, commit d43da82-dirty",
            "dirty build marks the known commit");
    require(format_plugin_build_label("private build", "Phase 16", "unknown", true) ==
                "private build, Phase 16, commit unknown",
            "unknown commit has no dirty marker");
    require(format_plugin_build_label("private build", "Phase 16", "", true) ==
                "private build, Phase 16, commit unknown",
            "empty commit falls back to unknown without dirty marker");
    require(format_plugin_build_label("private build", "", "d43da82", false) == "private build, commit d43da82",
            "empty phase is omitted");
    require(format_plugin_build_label("", "Phase 16", "d43da82", false) == "Phase 16, commit d43da82",
            "empty label is omitted");
    require(format_plugin_build_label("", "", "", false) == "commit unknown",
            "empty parts leave only the unknown commit");
}

void core_build_identity_uses_defaults() {
    require(std::string(PLUGIN_BUILD_PHASE).empty(), "core build has no plugin phase");
    require(std::string(PLUGIN_BUILD_COMMIT) == "unknown", "core build has no generated commit");
    require(PLUGIN_BUILD_DIRTY == 0, "core build is not marked dirty");
    require(plugin_build_label() == "public build, commit unknown", "core label retains visibility fallback");
    require(plugin_runtime_version_display() == "0.0.0 (public build, commit unknown)",
            "runtime version retains its shape");
    require(plugin_log_version_display() == "0.0.0; public build, commit unknown", "log version retains its shape");
}

void private_lab_default_gate_is_narrow() {
    require(plugin_is_private_dev_lab_build("Private Dev Lab", "private"),
            "Private Dev Lab/private build enables private lab behavior");
    require(!plugin_is_private_dev_lab_build("Private Dev Lab", "public"),
            "Private Dev Lab/public build does not enable private lab behavior");
    require(!plugin_is_private_dev_lab_build("Preview", "private"),
            "private visibility alone does not enable private lab behavior");
    require(!plugin_is_private_dev_lab_build(nullptr, "private"), "missing release channel is not private lab");
    require(!plugin_is_private_dev_lab_build("Private Dev Lab", nullptr), "missing visibility is not private lab");
}

void presenter_yolo26s_lab_preset_maps_to_experimental_model() {
    const UserPresetDefinition& preset = user_preset_for_id("presenter_yolo26s_lab");
    require(std::string(preset.id) == "presenter_yolo26s_lab", "YOLO26s lab preset exists");
    require(preset.auto_framing_enabled, "YOLO26s lab preset enables auto framing");
    require(preset.model_family == ModelFamily::YoloExperimental,
            "YOLO26s lab preset selects the experimental model family");
    require(preset.detector_model_quality == DetectorModelQuality::Yolo26sExperimental,
            "YOLO26s lab preset selects YOLO26s Experimental");
    require(preset.tracking_algorithm == TrackingAlgorithm::ByteTrack, "YOLO26s lab preset uses ByteTrack");
    require(preset.tracking_mode == TrackingMode::Presenter, "YOLO26s lab preset uses Presenter mode");
    require(preset.framing_preset == FramingPreset::Headroom, "YOLO26s lab preset uses Headroom framing");
    require(preset.tracking_sensitivity == TrackingSensitivity::Balanced,
            "YOLO26s lab preset uses Balanced sensitivity");
    require(preset.tracking_speed == 0.32, "YOLO26s lab preset keeps the smooth presenter speed");
    require(preset.min_zoom == 1.0, "YOLO26s lab preset keeps minimum zoom at 1.0");
    require(preset.max_zoom == 2.4, "YOLO26s lab preset keeps the smooth presenter max zoom");
    require(preset.detection_interval_ms == 150, "YOLO26s lab preset detects every 150 ms");
    require(preset.detector_score_floor == 0.30, "YOLO26s lab preset starts with a stricter detector score floor");
    require(preset.detection_confidence == 0.30, "YOLO26s lab preset preserves Simple IoU confidence");
}

void presenter_yolo26m_accuracy_lab_preset_maps_to_experimental_model() {
    const UserPresetDefinition& preset = user_preset_for_id("presenter_yolo26m_accuracy_lab");
    require(std::string(preset.id) == "presenter_yolo26m_accuracy_lab", "YOLO26m accuracy lab preset exists");
    require(preset.auto_framing_enabled, "YOLO26m accuracy lab preset enables auto framing");
    require(preset.model_family == ModelFamily::YoloExperimental,
            "YOLO26m accuracy lab preset selects the experimental model family");
    require(preset.detector_model_quality == DetectorModelQuality::Yolo26mExperimental,
            "YOLO26m accuracy lab preset selects YOLO26m Experimental");
    require(preset.tracking_algorithm == TrackingAlgorithm::ByteTrack, "YOLO26m accuracy lab preset uses ByteTrack");
    require(preset.tracking_mode == TrackingMode::Presenter, "YOLO26m accuracy lab preset uses Presenter mode");
    require(preset.framing_preset == FramingPreset::Headroom, "YOLO26m accuracy lab preset uses Headroom framing");
    require(preset.tracking_sensitivity == TrackingSensitivity::Balanced,
            "YOLO26m accuracy lab preset uses Balanced sensitivity");
    require(preset.tracking_speed == 0.28, "YOLO26m accuracy lab preset is slightly smoother than YOLO26s");
    require(preset.min_zoom == 1.0, "YOLO26m accuracy lab preset keeps minimum zoom at 1.0");
    require(preset.max_zoom == 2.4, "YOLO26m accuracy lab preset keeps the smooth presenter max zoom");
    require(preset.detection_interval_ms == 280, "YOLO26m accuracy lab preset uses a CPU-friendly interval");
    require(preset.detector_score_floor == 0.25, "YOLO26m accuracy lab preset allows moderate score floor");
    require(preset.detection_confidence == 0.30, "YOLO26m accuracy lab preset preserves Simple IoU confidence");
}

void presenter_yolo26m_accuracy_lab_preserves_explicit_directml() {
    AutoFramingSettings settings = default_settings();
    settings.detector_backend = DetectorBackend::OnnxRuntimeDirectMl;

    settings = apply_user_preset_to_settings(settings, user_preset_for_id("presenter_yolo26m_accuracy_lab"));

    require(settings.detector_backend == DetectorBackend::OnnxRuntimeDirectMl,
            "YOLO26m accuracy preset preserves explicit DirectML backend");
    require(settings.model_family == ModelFamily::YoloExperimental, "YOLO26m accuracy preset keeps YOLO family");
    require(settings.detector_model_quality == DetectorModelQuality::Yolo26mExperimental,
            "YOLO26m accuracy preset applies YOLO26m quality");
}

void presenter_pose_lab_preset_enables_auxiliary_pose_only() {
    const UserPresetDefinition& preset = user_preset_for_id("presenter_pose_lab");
    require(std::string(preset.id) == "presenter_pose_lab", "Presenter Pose Lab preset exists");
    require(preset.model_family == ModelFamily::YoloExperimental, "pose lab uses YOLO detection family");
    require(preset.detector_model_quality == DetectorModelQuality::Yolo26sExperimental,
            "pose lab preserves YOLO26s detection default");
    require(preset.tracking_algorithm == TrackingAlgorithm::ByteTrack, "pose lab retains ByteTrack identity tracking");
    require(preset.pose_framing_mode == PoseFramingMode::Auto, "pose lab enables pose framing");
    require(preset.pose_model_quality == PoseModelQuality::Yolo26nPoseExperimental, "pose lab selects YOLO26n pose");
    require(preset.pose_interval_ms == 300, "pose lab uses conservative pose cadence");

    AutoFramingSettings settings = apply_user_preset_to_settings(default_settings(), preset);
    require(settings.pose_framing_mode == PoseFramingMode::Auto, "preset applies pose framing setting");
    require(settings.pose_model_path.empty(), "preset does not reuse detector custom path for pose");
    require(std::string(pose_model_filename(settings.pose_model_quality)) == "yolo26n-pose.onnx",
            "built-in pose file resolves separately");
    require(pose_model_missing_detail().find("download_yolo26_pose_model.ps1") != std::string::npos,
            "missing pose message is actionable");
}

void presenter_yolo26s_lab_preset_does_not_use_custom_yolo_path() {
    AutoFramingSettings settings = default_settings();
    settings.model_family = ModelFamily::YoloExperimental;
    settings.detector_model_quality = DetectorModelQuality::CustomYolo;
    settings.model_path = "C:/models/custom-yolo.onnx";
    settings.nms_threshold = 0.55;

    settings = apply_user_preset_to_settings(settings, user_preset_for_id("presenter_yolo26s_lab"));

    require(settings.model_family == ModelFamily::YoloExperimental, "YOLO26s lab preset keeps YOLO family");
    require(settings.detector_model_quality == DetectorModelQuality::Yolo26sExperimental,
            "YOLO26s lab preset uses the built-in YOLO26s quality");
    require(!detector_model_quality_uses_custom_path(settings.detector_model_quality),
            "YOLO26s lab preset does not select Custom YOLO");
    require(settings.model_path.empty(), "YOLO26s lab preset clears custom model paths");
    require(settings.nms_threshold == 0.55, "YOLO26s lab preset preserves NMS threshold");
}

void yolox_user_presets_remain_yolox_family() {
    const char* preset_ids[] = {"presenter_smooth", "presenter_fast", "group", "accurate_slower", "low_cpu"};
    for (const char* id : preset_ids) {
        const UserPresetDefinition& preset = user_preset_for_id(id);
        require(preset.model_family == ModelFamily::YoloX, std::string(id) + " remains a YOLOX preset");
        require(detector_model_quality_is_yolox(preset.detector_model_quality),
                std::string(id) + " selects a YOLOX model quality");
    }
}

void yolo26_bytetrack_uses_internal_candidate_floor_without_loosened_yolox() {
    AutoFramingSettings yolo26 =
        apply_user_preset_to_settings(default_settings(), user_preset_for_id("presenter_yolo26s_lab"));
    require(detector_candidate_floor_for_settings(yolo26) == 0.04f,
            "YOLO26 plus ByteTrack emits candidates down to 0.04");

    yolo26.tracking_algorithm = TrackingAlgorithm::SimpleIou;
    require(detector_candidate_floor_for_settings(yolo26) == static_cast<float>(yolo26.detection_confidence),
            "Simple IoU keeps its configured detection confidence");

    AutoFramingSettings yolox = default_settings();
    yolox.detector_score_floor = 0.30;
    require(detector_candidate_floor_for_settings(yolox) == 0.30f,
            "YOLOX ByteTrack keeps its configured detector floor");
}

void switching_from_yolo26s_to_yolox_preset_restores_yolox_settings() {
    AutoFramingSettings settings = default_settings();
    settings = apply_user_preset_to_settings(settings, user_preset_for_id("presenter_yolo26s_lab"));
    settings = apply_user_preset_to_settings(settings, user_preset_for_id("presenter_smooth"));

    require(settings.model_family == ModelFamily::YoloX, "Presenter Smooth restores YOLOX model family");
    require(settings.detector_model_quality == DetectorModelQuality::BalancedTiny,
            "Presenter Smooth restores YOLOX-Tiny");
    require(settings.detector_backend == DetectorBackend::OnnxRuntimeCpu, "Presenter Smooth keeps CPU backend");
    require(settings.min_zoom == 1.0, "Presenter Smooth restores valid minimum zoom");
    require(settings.max_zoom == 2.4, "Presenter Smooth restores valid maximum zoom");
    require(settings.model_path.empty(), "Presenter Smooth does not retain a custom model path");
}

void yolo26s_model_options_parse_and_display() {
    require(detector_model_quality_from_string("yolo26s_experimental") == DetectorModelQuality::Yolo26sExperimental,
            "YOLO26s option parses");
    require(detector_model_quality_from_string("yolo26m_experimental") == DetectorModelQuality::Yolo26mExperimental,
            "YOLO26m option parses");
    require(detector_model_quality_from_string("custom_yolo") == DetectorModelQuality::CustomYolo,
            "Custom YOLO ONNX option parses");
    require(std::string(detector_model_quality_to_string(DetectorModelQuality::Yolo26sExperimental)) ==
                "yolo26s_experimental",
            "YOLO26s option serializes");
    require(std::string(detector_model_quality_to_string(DetectorModelQuality::Yolo26mExperimental)) ==
                "yolo26m_experimental",
            "YOLO26m option serializes");
    require(std::string(detector_model_filename(DetectorModelQuality::Yolo26sExperimental)) == "yolo26s.onnx",
            "YOLO26s resolves to yolo26s.onnx");
    require(std::string(detector_model_filename(DetectorModelQuality::Yolo26mExperimental)) == "yolo26m.onnx",
            "YOLO26m resolves to yolo26m.onnx");
    require(detector_model_quality_uses_custom_path(DetectorModelQuality::CustomYolo),
            "Custom YOLO uses the custom model path");
}

void model_quality_is_sanitized_for_selected_family() {
    AutoFramingSettings experimental = default_settings();
    experimental.model_family = ModelFamily::YoloExperimental;
    experimental.detector_model_quality = DetectorModelQuality::BalancedTiny;
    experimental = sanitize_settings(experimental);
    require(experimental.detector_model_quality == DetectorModelQuality::Yolo26sExperimental,
            "experimental family defaults to YOLO26s when given a YOLOX quality");

    AutoFramingSettings yolox = default_settings();
    yolox.model_family = ModelFamily::YoloX;
    yolox.detector_model_quality = DetectorModelQuality::CustomYolo;
    yolox = sanitize_settings(yolox);
    require(yolox.detector_model_quality == DetectorModelQuality::BalancedTiny,
            "YOLOX family defaults to YOLOX-Tiny when given an experimental quality");
}

void yolo26s_missing_model_message_is_actionable() {
    const std::string detail =
        detector_model_missing_detail(ModelFamily::YoloExperimental, DetectorModelQuality::Yolo26sExperimental);
    require(detail == "YOLO26s model file was not found. Run scripts/download_yolo26_model.ps1 -Model yolo26s first.",
            "YOLO26s missing model message points to the export script");

    const std::string medium_detail =
        detector_model_missing_detail(ModelFamily::YoloExperimental, DetectorModelQuality::Yolo26mExperimental);
    require(medium_detail ==
                "YOLO26m model file was not found. Run scripts/download_yolo26_model.ps1 -Model yolo26m first.",
            "YOLO26m missing model message points to the export script");
}

void auto_framing_enabled_defaults_to_true() {
    const AutoFramingSettings settings = default_settings();
    require(settings.auto_framing_enabled, "auto framing is enabled by default");
}

void min_zoom_defaults_to_one() {
    const AutoFramingSettings settings = default_settings();
    require(settings.min_zoom == 1.0, "minimum zoom defaults to 1.0");
}

void min_zoom_is_clamped_to_sanitized_max_zoom() {
    AutoFramingSettings settings = default_settings();
    settings.min_zoom = 3.0;
    settings.max_zoom = 2.0;

    const AutoFramingSettings sanitized = sanitize_settings(settings);
    require(sanitized.max_zoom == 2.0, "max zoom keeps configured value");
    require(sanitized.min_zoom == 2.0, "minimum zoom is clamped to max zoom");

    settings.min_zoom = 0.5;
    settings.max_zoom = 0.5;
    const AutoFramingSettings lower_bound = sanitize_settings(settings);
    require(lower_bound.max_zoom == 1.0, "max zoom is clamped to lower bound");
    require(lower_bound.min_zoom == 1.0, "minimum zoom follows sanitized max lower bound");
}

void max_zoom_is_clamped_to_supported_range() {
    AutoFramingSettings settings = default_settings();
    settings.min_zoom = 1.0;
    settings.max_zoom = 0.5;

    const AutoFramingSettings lower_bound = sanitize_settings(settings);
    require(lower_bound.max_zoom == 1.0, "max zoom lower bound is 1.0");
    require(lower_bound.min_zoom == 1.0, "minimum zoom remains valid after max lower bound clamp");

    settings.min_zoom = 9.0;
    settings.max_zoom = 12.0;
    const AutoFramingSettings upper_bound = sanitize_settings(settings);
    require(upper_bound.max_zoom == 8.0, "max zoom upper bound is 8.0");
    require(upper_bound.min_zoom == 8.0, "minimum zoom clamps to sanitized max upper bound");
}

void non_finite_double_settings_are_sanitized() {
    struct SettingRange {
        const char* name;
        double AutoFramingSettings::* member;
        double lower;
        double upper;
    };
    constexpr SettingRange ranges[] = {
        {"tracking_speed", &AutoFramingSettings::tracking_speed, 0.01, 1.0},
        {"max_zoom", &AutoFramingSettings::max_zoom, 1.0, 8.0},
        {"min_zoom", &AutoFramingSettings::min_zoom, 1.0, 2.4},
        {"dead_zone", &AutoFramingSettings::dead_zone, 0.0, 0.45},
        {"detection_confidence", &AutoFramingSettings::detection_confidence, 0.01, 0.99},
        {"detector_score_floor", &AutoFramingSettings::detector_score_floor, 0.01, 0.99},
        {"nms_threshold", &AutoFramingSettings::nms_threshold, 0.05, 0.95},
        {"bytetrack_track_high_thresh", &AutoFramingSettings::bytetrack_track_high_thresh, 0.0, 0.99},
        {"bytetrack_track_low_thresh", &AutoFramingSettings::bytetrack_track_low_thresh, 0.0, 0.99},
        {"bytetrack_new_track_thresh", &AutoFramingSettings::bytetrack_new_track_thresh, 0.0, 0.99},
        {"bytetrack_match_thresh", &AutoFramingSettings::bytetrack_match_thresh, 0.0, 0.99},
    };
    constexpr double nan = std::numeric_limits<double>::quiet_NaN();
    constexpr double infinity = std::numeric_limits<double>::infinity();
    const auto defaults = sanitize_settings(AutoFramingSettings{});
    for (const auto& range : ranges) {
        const auto member = range.member;
        const std::string name = range.name;
        const double inputs[] = {nan, -infinity, infinity};
        const double expected[] = {defaults.*member, range.lower, range.upper};
        for (size_t i = 0; i < 3; ++i) {
            AutoFramingSettings settings;
            settings.*member = inputs[i];
            const auto sanitized = sanitize_settings(settings);
            require(sanitized.*member == expected[i],
                    name + " gives the expected result for input " + std::to_string(inputs[i]));
            const auto repeated = sanitize_settings(sanitized);
            for (const auto& other : ranges) {
                require(sanitized.*(other.member) == repeated.*(other.member),
                        name + " sanitization is idempotent for " + other.name);
            }
            require(sanitized.detection_interval_ms == repeated.detection_interval_ms &&
                        sanitized.pose_interval_ms == repeated.pose_interval_ms &&
                        sanitized.bytetrack_track_buffer_frames == repeated.bytetrack_track_buffer_frames &&
                        sanitized.detector_model_quality == repeated.detector_model_quality,
                    name + " sanitization is idempotent for the other sanitized fields");
        }
    }

    AutoFramingSettings settings;
    settings.max_zoom = nan;
    settings.min_zoom = infinity;
    const auto sanitized = sanitize_settings(settings);
    require(sanitized.max_zoom == defaults.max_zoom && sanitized.min_zoom == defaults.max_zoom,
            "minimum zoom is clamped after resolving NaN maximum zoom");
}

void presets_keep_processing_and_apply_other_fields() {
    for (const auto& preset : user_presets) {
        for (const auto backend :
             {DetectorBackend::OnnxRuntimeCpu, DetectorBackend::OnnxRuntimeDirectMl, DetectorBackend::Mock}) {
            AutoFramingSettings input = default_settings();
            input.detector_backend = backend;
            input.auto_framing_enabled = !preset.auto_framing_enabled;
            input.model_family =
                preset.model_family == ModelFamily::YoloX ? ModelFamily::YoloExperimental : ModelFamily::YoloX;
            input.detector_model_quality = DetectorModelQuality::FastNano;
            input.model_path = "custom-detector.onnx";
            input.tracking_algorithm = TrackingAlgorithm::SimpleIou;
            input.tracking_mode =
                preset.tracking_mode == TrackingMode::Group ? TrackingMode::Presenter : TrackingMode::Group;
            input.framing_preset = FramingPreset::Tight;
            input.tracking_sensitivity = TrackingSensitivity::Persistent;
            input.tracking_speed = 0.90;
            input.min_zoom = 1.20;
            input.max_zoom = 4.00;
            input.detection_interval_ms = 1100;
            input.detector_score_floor = 0.42;
            input.detection_confidence = 0.58;
            input.pose_framing_mode =
                preset.pose_framing_mode == PoseFramingMode::Off ? PoseFramingMode::Auto : PoseFramingMode::Off;
            input.pose_model_quality = PoseModelQuality::CustomPoseOnnx;
            input.pose_model_path = "custom-pose.onnx";
            input.pose_interval_ms = 700;
            input.bytetrack_track_high_thresh = 0.62;
            input.bytetrack_track_low_thresh = 0.13;
            input.bytetrack_new_track_thresh = 0.78;
            input.bytetrack_match_thresh = 0.35;
            input.bytetrack_track_buffer_frames = 120;
            input.dead_zone = 0.22;
            input.debug_overlay = true;
            input.use_mock_detector = true;
            input.nms_threshold = 0.60;
            input.subject_lock_mode = SubjectLockMode::Manual;

            const auto result = apply_user_preset_to_settings(input, preset);
            const std::string context = std::string(preset.id) + " / " + detector_backend_to_string(backend);
            require(result.detector_backend == backend, context + " keeps processing");
            require(result.auto_framing_enabled == preset.auto_framing_enabled, context + " applies enabled setting");
            require(result.model_family == preset.model_family &&
                        result.detector_model_quality == preset.detector_model_quality && result.model_path.empty(),
                    context + " applies model settings");
            require(result.tracking_algorithm == preset.tracking_algorithm &&
                        result.tracking_mode == preset.tracking_mode &&
                        result.framing_preset == preset.framing_preset &&
                        result.tracking_sensitivity == preset.tracking_sensitivity &&
                        result.tracking_speed == preset.tracking_speed,
                    context + " applies tracking settings");
            require(result.min_zoom == preset.min_zoom && result.max_zoom == preset.max_zoom,
                    context + " applies zoom limits");
            require(result.detection_interval_ms == preset.detection_interval_ms &&
                        result.detector_score_floor == preset.detector_score_floor &&
                        result.detection_confidence == preset.detection_confidence,
                    context + " applies detector settings");
            require(result.pose_framing_mode == preset.pose_framing_mode &&
                        result.pose_model_quality == preset.pose_model_quality && result.pose_model_path.empty() &&
                        result.pose_interval_ms == preset.pose_interval_ms,
                    context + " applies pose settings");
            require(result.bytetrack_track_high_thresh == 0.0 && result.bytetrack_track_low_thresh == 0.0 &&
                        result.bytetrack_new_track_thresh == 0.0 && result.bytetrack_match_thresh == 0.0 &&
                        result.bytetrack_track_buffer_frames == 0,
                    context + " clears ByteTrack overrides");
            require(result.dead_zone == input.dead_zone && result.debug_overlay == input.debug_overlay &&
                        result.use_mock_detector == input.use_mock_detector &&
                        result.nms_threshold == input.nms_threshold &&
                        result.subject_lock_mode == input.subject_lock_mode,
                    context + " keeps settings outside the preset");
        }
    }
}

auto settings_fields(const AutoFramingSettings& settings) {
    return std::tie(
        settings.auto_framing_enabled, settings.tracking_speed, settings.tracking_algorithm,
        settings.tracking_sensitivity, settings.min_zoom, settings.max_zoom, settings.framing_preset,
        settings.tracking_mode, settings.detection_interval_ms, settings.dead_zone, settings.debug_overlay,
        settings.use_mock_detector, settings.detector_backend, settings.model_family, settings.detector_model_quality,
        settings.model_path, settings.detection_confidence, settings.detector_score_floor, settings.nms_threshold,
        settings.bytetrack_track_high_thresh, settings.bytetrack_track_low_thresh, settings.bytetrack_new_track_thresh,
        settings.bytetrack_match_thresh, settings.bytetrack_track_buffer_frames, settings.subject_lock_mode,
        settings.pose_framing_mode, settings.pose_model_quality, settings.pose_model_path, settings.pose_interval_ms);
}

ChannelSettings check_channel_settings(const AutoFramingSettings& input, std::string_view id,
                                       const AutoFramingSettings& expected, std::string_view expected_id,
                                       bool changed) {
    const ChannelSettings result = normalize_channel_settings(input, id, false);
    require(settings_fields(result.settings) == settings_fields(expected), "public channel settings match");
    require(result.preset_id == expected_id && result.changed() == changed, "public channel preset and change flag");

    const ChannelSettings repeated = normalize_channel_settings(result.settings, result.preset_id, false);
    require(!repeated.changed() && repeated.preset_id == expected_id &&
                settings_fields(repeated.settings) == settings_fields(expected),
            "channel normalization is idempotent");

    // T6 covers each input from T1 through T5 and T7.
    const ChannelSettings private_result = normalize_channel_settings(input, id, true);
    require(settings_fields(private_result.settings) == settings_fields(input) && private_result.preset_id == id &&
                !private_result.changed() && !private_result.preset_replaced,
            "private channel keeps its settings and preset");
    return result;
}

void public_channel_replaces_lab_presets() {
    for (const char* id :
         {private_lab_default_user_preset_id, "presenter_yolo26m_accuracy_lab", "presenter_pose_lab"}) {
        auto input = apply_user_preset_to_settings(default_settings(), user_preset_for_id(id, true));
        input.pose_framing_mode = PoseFramingMode::Auto;
        input.detector_backend = DetectorBackend::OnnxRuntimeDirectMl;
        input.pose_model_path = "custom-pose.onnx";
        input.bytetrack_match_thresh = 0.42;
        const auto expected = apply_user_preset_to_settings(input, user_preset_for_id(public_default_user_preset_id));
        const auto result = check_channel_settings(input, id, expected, public_default_user_preset_id, true);
        require(result.preset_replaced, "lab preset is replaced in full");
        const auto& change = result.changes.front();
        require(std::string_view(change.key) == setting_keys::user_preset && change.original == id &&
                    change.replacement == public_default_user_preset_id,
                "the preset change records its original and replacement ids");
    }
}

void public_channel_normalizes_experimental_detector_choices() {
    AutoFramingSettings input = default_settings();
    input.model_family = ModelFamily::YoloExperimental;
    input.detector_model_quality = DetectorModelQuality::Yolo26sExperimental;
    input.detector_score_floor = 0.30;
    input.model_path = "unused-model.onnx";
    auto expected = input;
    expected.model_family = ModelFamily::YoloX;
    expected.detector_model_quality = DetectorModelQuality::BalancedTiny;
    for (const auto id : {public_default_user_preset_id, "", "unknown_preset"}) {
        const auto result = check_channel_settings(input, id, expected, id, true);
        require(!result.preset_replaced && result.changes.size() == 2, "only family and quality change");
    }

    input.detector_model_quality = DetectorModelQuality::CustomYolo;
    expected.model_path.clear();
    check_channel_settings(input, public_default_user_preset_id, expected, public_default_user_preset_id, true);

    input.model_family = ModelFamily::YoloX;
    const auto result =
        check_channel_settings(input, public_default_user_preset_id, expected, public_default_user_preset_id, true);
    require(result.changes.size() == 2, "custom YOLO quality clears its path even with a saved YOLOX family");
    const auto& change = result.changes.back();
    require(std::string_view(change.key) == setting_keys::model_path && change.original == input.model_path &&
                change.replacement.empty(),
            "the path change retains the original and replacement values");

    input.detector_model_quality = DetectorModelQuality::Custom;
    check_channel_settings(input, public_default_user_preset_id, input, public_default_user_preset_id, false);
}

void public_channel_turns_pose_off_and_keeps_pose_parameters() {
    auto input = default_settings();
    input.pose_framing_mode = PoseFramingMode::Auto;
    input.pose_model_quality = PoseModelQuality::CustomPoseOnnx;
    input.pose_model_path = "custom-pose.onnx";
    input.pose_interval_ms = 700;
    auto expected = input;
    expected.pose_framing_mode = PoseFramingMode::Off;
    const auto result =
        check_channel_settings(input, public_default_user_preset_id, expected, public_default_user_preset_id, true);
    const auto& change = result.changes.front();
    require(result.changes.size() == 1 && std::string_view(change.key) == setting_keys::pose_framing_mode &&
                change.original == "auto" && change.replacement == "off",
            "only the pose mode changes");
}

void public_channel_keeps_public_preset_settings() {
    for (const char* id : {public_default_user_preset_id, "presenter_fast", "group", "accurate_slower", "low_cpu"}) {
        const auto input = apply_user_preset_to_settings(default_settings(), user_preset_for_id(id, true));
        check_channel_settings(input, id, input, id, false);
    }
}

void public_channel_never_returns_lab_missing_model_text() {
    for (const auto family : {ModelFamily::YoloX, ModelFamily::YoloExperimental}) {
        for (const auto quality :
             {DetectorModelQuality::FastNano, DetectorModelQuality::BalancedTiny, DetectorModelQuality::AccurateSmall,
              DetectorModelQuality::Custom, DetectorModelQuality::Yolo26sExperimental,
              DetectorModelQuality::Yolo26mExperimental, DetectorModelQuality::CustomYolo}) {
            auto input = default_settings();
            input.model_family = family;
            input.detector_model_quality = quality;
            input.pose_framing_mode = PoseFramingMode::Auto;
            const auto result = normalize_channel_settings(input, public_default_user_preset_id, false);
            const auto& settings = result.settings;
            require(settings.model_family == ModelFamily::YoloX &&
                        detector_model_quality_is_yolox(settings.detector_model_quality),
                    "every saved family and quality normalize to a YOLOX option");
            const std::string detail =
                detector_model_missing_detail(settings.model_family, settings.detector_model_quality);
            require(detail.find("script") == std::string::npos && detail.find("YOLO26") == std::string::npos &&
                        detail.find("yolo26") == std::string::npos &&
                        settings.pose_framing_mode == PoseFramingMode::Off,
                    "normalized settings cannot use the lab missing-model details");
        }
    }
}

void preset_lookup_obeys_the_build_channel() {
    for (const char* id :
         {private_lab_default_user_preset_id, "presenter_yolo26m_accuracy_lab", "presenter_pose_lab"}) {
        require(std::string_view(user_preset_for_id(id, false).id) == public_default_user_preset_id,
                "public lookup replaces lab preset");
        require(std::string_view(user_preset_for_id(id, true).id) == id, "private lookup keeps lab preset");
    }
    for (const char* id : {public_default_user_preset_id, "presenter_fast", "group", "accurate_slower", "low_cpu"}) {
        require(std::string_view(user_preset_for_id(id, false).id) == id &&
                    std::string_view(user_preset_for_id(id, true).id) == id,
                "both channels keep public presets");
    }
}

void detector_backend_display_strings_are_runtime_ready() {
    require(std::string(detector_backend_display(DetectorBackend::OnnxRuntimeCpu)) == "ONNX Runtime CPU",
            "CPU display string is unchanged");
    require(std::string(detector_backend_display(DetectorBackend::OnnxRuntimeDirectMl)) ==
                "ONNX Runtime DirectML (Experimental)",
            "DirectML display string marks the backend experimental");
    require(std::string(detector_backend_display(DetectorBackend::Mock)) == "Mock", "Mock display string is unchanged");
}

void detector_signatures_separate_cpu_and_directml() {
    AutoFramingSettings cpu = default_settings();
    cpu.detector_backend = DetectorBackend::OnnxRuntimeCpu;
    cpu.detector_model_quality = DetectorModelQuality::BalancedTiny;
    cpu.detector_score_floor = 0.05;
    cpu.nms_threshold = 0.45;

    AutoFramingSettings directml = cpu;
    directml.detector_backend = DetectorBackend::OnnxRuntimeDirectMl;

    const std::string cpu_signature = detector_signature_for_settings(cpu, "models/yolox_tiny.onnx");
    const std::string directml_signature = detector_signature_for_settings(directml, "models/yolox_tiny.onnx");

    require(cpu_signature != directml_signature, "CPU and DirectML signatures differ");
    require(cpu_signature.find("onnxruntime_cpu") == 0, "CPU signature includes CPU backend");
    require(directml_signature.find("onnxruntime_directml") == 0, "DirectML signature includes DirectML backend");
}

void detector_signature_separates_yolox_and_yolo26s() {
    AutoFramingSettings yolox = default_settings();
    yolox.detector_backend = DetectorBackend::OnnxRuntimeCpu;
    yolox.model_family = ModelFamily::YoloX;
    yolox.detector_model_quality = DetectorModelQuality::BalancedTiny;

    AutoFramingSettings yolo26 = yolox;
    yolo26.model_family = ModelFamily::YoloExperimental;
    yolo26.detector_model_quality = DetectorModelQuality::Yolo26sExperimental;
    AutoFramingSettings yolo26m = yolox;
    yolo26m.model_family = ModelFamily::YoloExperimental;
    yolo26m.detector_model_quality = DetectorModelQuality::Yolo26mExperimental;

    const std::string yolox_signature = detector_signature_for_settings(yolox, "models/yolox_tiny.onnx");
    const std::string yolo26_signature = detector_signature_for_settings(yolo26, "models/yolo26s.onnx");
    const std::string yolo26m_signature = detector_signature_for_settings(yolo26m, "models/yolo26m.onnx");

    require(yolox_signature != yolo26_signature, "YOLOX and YOLO26s signatures differ");
    require(yolo26_signature != yolo26m_signature, "YOLO26s and YOLO26m signatures differ");
    require(yolox_signature.find("yolox") != std::string::npos, "YOLOX signature includes model family");
    require(yolo26_signature.find("yolo_experimental") != std::string::npos,
            "YOLO26 signature includes experimental family");
    require(yolo26m_signature.find("yolo26m_experimental") != std::string::npos,
            "YOLO26m signature includes model option");
}

void onnx_backend_helper_includes_cpu_and_directml_only() {
    require(detector_backend_uses_onnx(DetectorBackend::OnnxRuntimeCpu), "CPU uses ONNX capture path");
    require(detector_backend_uses_onnx(DetectorBackend::OnnxRuntimeDirectMl), "DirectML uses ONNX capture path");
    require(!detector_backend_uses_onnx(DetectorBackend::Mock), "Mock does not use ONNX capture path");
}

void missing_model_log_lines_name_the_file_only() {
    require(detector_model_missing_log(2, ModelFamily::YoloX, DetectorModelQuality::AccurateSmall) ==
                "[obs-auto-framing] detector model missing for generation=2 model_family=YOLOX "
                "model_variant=Accurate / Slower - YOLOX-S model_file=yolox_s.onnx; person detection is off "
                "until this file is in the plugin's models folder or another model is chosen",
            "missing YOLOX-S warning");
    require(detector_model_missing_log(7, ModelFamily::YoloX, DetectorModelQuality::FastNano) ==
                "[obs-auto-framing] detector model missing for generation=7 model_family=YOLOX "
                "model_variant=Fast - YOLOX-Nano model_file=yolox_nano.onnx; person detection is off until "
                "this file is in the plugin's models folder or another model is chosen",
            "missing YOLOX-Nano warning");
    require(detector_model_missing_log(1, ModelFamily::YoloX, DetectorModelQuality::BalancedTiny) ==
                "[obs-auto-framing] detector model missing for generation=1 model_family=YOLOX "
                "model_variant=Balanced - YOLOX-Tiny model_file=yolox_tiny.onnx; person detection is off until "
                "this file is in the plugin's models folder or another model is chosen",
            "missing YOLOX-Tiny warning");
    require(detector_model_missing_log(3, ModelFamily::YoloExperimental, DetectorModelQuality::Yolo26sExperimental) ==
                "[obs-auto-framing] detector model missing for generation=3 model_family=YOLO / YOLO26 "
                "Experimental model_variant=YOLO26s Experimental model_file=yolo26s.onnx; person detection is "
                "off until this file is in the plugin's models folder or another model is chosen",
            "missing YOLO26s warning");
    require(detector_model_missing_log(3, ModelFamily::YoloExperimental, DetectorModelQuality::Yolo26mExperimental) ==
                "[obs-auto-framing] detector model missing for generation=3 model_family=YOLO / YOLO26 "
                "Experimental model_variant=YOLO26m Experimental model_file=yolo26m.onnx; person detection is "
                "off until this file is in the plugin's models folder or another model is chosen",
            "missing YOLO26m warning");
    require(detector_model_missing_log(4, ModelFamily::YoloX, DetectorModelQuality::Custom) ==
                "[obs-auto-framing] detector model missing for generation=4 model_family=YOLOX "
                "model_variant=Custom ONNX model_file=custom path; person detection is off until the Custom "
                "Model Path points to an existing file or another model is chosen",
            "missing Custom ONNX warning");
    require(detector_model_missing_log(4, ModelFamily::YoloExperimental, DetectorModelQuality::CustomYolo) ==
                "[obs-auto-framing] detector model missing for generation=4 model_family=YOLO / YOLO26 "
                "Experimental model_variant=Custom YOLO ONNX model_file=custom path; person detection is off "
                "until the Custom Model Path points to an existing file or another model is chosen",
            "missing Custom YOLO ONNX warning");
    require(
        detector_model_missing_log(18446744073709551615ULL, ModelFamily::YoloX, DetectorModelQuality::BalancedTiny) ==
            "[obs-auto-framing] detector model missing for generation=18446744073709551615 "
            "model_family=YOLOX model_variant=Balanced - YOLOX-Tiny model_file=yolox_tiny.onnx; person "
            "detection is off until this file is in the plugin's models folder or another model is chosen",
        "missing detector warning with maximum generation");
    require(detector_unavailable_log(2, DetectorBackend::OnnxRuntimeCpu, ModelFamily::YoloX,
                                     DetectorModelQuality::BalancedTiny) ==
                "[obs-auto-framing] detector unavailable for generation=2 backend=ONNX Runtime CPU "
                "model_family=YOLOX model_variant=Balanced - YOLOX-Tiny; the error is logged above",
            "unavailable CPU detector warning");
    require(detector_unavailable_log(9, DetectorBackend::OnnxRuntimeDirectMl, ModelFamily::YoloExperimental,
                                     DetectorModelQuality::Yolo26sExperimental) ==
                "[obs-auto-framing] detector unavailable for generation=9 backend=ONNX Runtime DirectML "
                "(Experimental) model_family=YOLO / YOLO26 Experimental model_variant=YOLO26s Experimental; "
                "the error is logged above",
            "unavailable DirectML detector warning");
    require(pose_model_missing_log(5, PoseModelQuality::Yolo26nPoseExperimental) ==
                "[obs-auto-framing] pose model missing for generation=5 model_file=yolo26n-pose.onnx; pose "
                "framing is off until this file is in the plugin's models folder",
            "missing bundled pose model warning");
    require(pose_model_missing_log(6, PoseModelQuality::CustomPoseOnnx) ==
                "[obs-auto-framing] pose model missing for generation=6 model_file=custom path; pose framing "
                "is off until the custom pose model path points to an existing file",
            "missing custom pose model warning");
}

} // namespace

int main() {
    try {
        new_obs_filters_default_to_lock_current_person();
        legacy_unset_filters_keep_subject_lock_off();
        auto_framing_enabled_defaults_to_true();
        min_zoom_defaults_to_one();
        min_zoom_is_clamped_to_sanitized_max_zoom();
        max_zoom_is_clamped_to_supported_range();
        non_finite_double_settings_are_sanitized();
        detector_backend_parses_directml_and_keeps_cpu_default();
        model_family_defaults_to_yolox();
        build_identity_formats_optional_parts();
        core_build_identity_uses_defaults();
        private_lab_default_gate_is_narrow();
        presenter_yolo26s_lab_preset_maps_to_experimental_model();
        presenter_yolo26m_accuracy_lab_preset_maps_to_experimental_model();
        presenter_yolo26m_accuracy_lab_preserves_explicit_directml();
        presenter_pose_lab_preset_enables_auxiliary_pose_only();
        presenter_yolo26s_lab_preset_does_not_use_custom_yolo_path();
        yolox_user_presets_remain_yolox_family();
        yolo26_bytetrack_uses_internal_candidate_floor_without_loosened_yolox();
        switching_from_yolo26s_to_yolox_preset_restores_yolox_settings();
        yolo26s_model_options_parse_and_display();
        model_quality_is_sanitized_for_selected_family();
        yolo26s_missing_model_message_is_actionable();
        presets_keep_processing_and_apply_other_fields();
        public_channel_replaces_lab_presets();
        public_channel_normalizes_experimental_detector_choices();
        public_channel_turns_pose_off_and_keeps_pose_parameters();
        public_channel_keeps_public_preset_settings();
        public_channel_never_returns_lab_missing_model_text();
        preset_lookup_obeys_the_build_channel();
        detector_backend_display_strings_are_runtime_ready();
        detector_signatures_separate_cpu_and_directml();
        detector_signature_separates_yolox_and_yolo26s();
        onnx_backend_helper_includes_cpu_and_directml_only();
        missing_model_log_lines_name_the_file_only();
    } catch (const std::exception& error) {
        std::cerr << "settings_tests failed: " << error.what() << '\n';
        return 1;
    }

    std::cout << "settings_tests passed\n";
    return 0;
}
