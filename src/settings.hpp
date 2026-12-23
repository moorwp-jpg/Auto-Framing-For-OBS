#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace autoframing {

namespace setting_keys {
inline constexpr const char* auto_framing_enabled = "auto_framing_enabled";
inline constexpr const char* user_preset = "user_preset";
inline constexpr const char* tracking_speed = "tracking_speed";
inline constexpr const char* tracking_algorithm = "tracking_algorithm";
inline constexpr const char* tracking_sensitivity = "tracking_sensitivity";
inline constexpr const char* min_zoom = "min_zoom";
inline constexpr const char* max_zoom = "max_zoom";
inline constexpr const char* framing_preset = "framing_preset";
inline constexpr const char* tracking_mode = "tracking_mode";
inline constexpr const char* detection_interval_ms = "detection_interval_ms";
inline constexpr const char* dead_zone = "dead_zone";
inline constexpr const char* debug_overlay = "debug_overlay";
inline constexpr const char* use_mock_detector = "use_mock_detector";
inline constexpr const char* detector_backend = "detector_backend";
inline constexpr const char* model_family = "model_family";
inline constexpr const char* detector_model_quality = "detector_model_quality";
inline constexpr const char* model_path = "model_path";
inline constexpr const char* detection_confidence = "detection_confidence";
inline constexpr const char* detector_score_floor = "detector_score_floor";
inline constexpr const char* nms_threshold = "nms_threshold";
inline constexpr const char* bytetrack_track_high_thresh = "bytetrack_track_high_thresh";
inline constexpr const char* bytetrack_track_low_thresh = "bytetrack_track_low_thresh";
inline constexpr const char* bytetrack_new_track_thresh = "bytetrack_new_track_thresh";
inline constexpr const char* bytetrack_match_thresh = "bytetrack_match_thresh";
inline constexpr const char* bytetrack_track_buffer_frames = "bytetrack_track_buffer_frames";
inline constexpr const char* subject_lock_mode = "subject_lock_mode";
inline constexpr const char* subject_lock_default_revision = "subject_lock_default_revision";
inline constexpr const char* pose_framing_mode = "pose_framing_mode";
inline constexpr const char* pose_model_quality = "pose_model_quality";
inline constexpr const char* pose_model_path = "pose_model_path";
inline constexpr const char* pose_interval_ms = "pose_interval_ms";
} // namespace setting_keys

enum class TrackingAlgorithm {
    SimpleIou,
    ByteTrack,
};

enum class TrackingSensitivity {
    Conservative,
    Balanced,
    Persistent,
};

enum class FramingPreset {
    Balanced,
    Tight,
    Headroom,
    FullBody,
};

enum class TrackingMode {
    Presenter,
    Group,
};

enum class DetectorBackend {
    Mock,
    OnnxRuntimeCpu,
    OnnxRuntimeDirectMl,
};

enum class ModelFamily {
    YoloX,
    YoloExperimental,
};

enum class DetectorModelQuality {
    FastNano,
    BalancedTiny,
    AccurateSmall,
    Custom,
    Yolo26sExperimental,
    Yolo26mExperimental,
    CustomYolo,
};

enum class SubjectLockMode {
    Off,
    AutoLockFirstSubject,
    Manual,
};

enum class PoseFramingMode { Off, Auto };
enum class PoseModelQuality { Yolo26nPoseExperimental, CustomPoseOnnx };

// Private-lab YOLO26 detector output floor. Matching and new-track admission
// remain ByteTrack responsibilities, not postprocessing responsibilities.
inline constexpr double yolo26_bytetrack_detector_candidate_floor = 0.04;

struct AutoFramingSettings {
    bool auto_framing_enabled = true;
    double tracking_speed = 0.32;
    TrackingAlgorithm tracking_algorithm = TrackingAlgorithm::ByteTrack;
    TrackingSensitivity tracking_sensitivity = TrackingSensitivity::Balanced;
    double min_zoom = 1.0;
    double max_zoom = 2.4;
    FramingPreset framing_preset = FramingPreset::Headroom;
    TrackingMode tracking_mode = TrackingMode::Presenter;
    uint32_t detection_interval_ms = 150;
    double dead_zone = 0.12;
    bool debug_overlay = false;
    bool use_mock_detector = false;
    DetectorBackend detector_backend = DetectorBackend::OnnxRuntimeCpu;
    ModelFamily model_family = ModelFamily::YoloX;
    DetectorModelQuality detector_model_quality = DetectorModelQuality::BalancedTiny;
    std::string model_path;
    double detection_confidence = 0.30;
    double detector_score_floor = 0.05;
    double nms_threshold = 0.45;
    double bytetrack_track_high_thresh = 0.0;
    double bytetrack_track_low_thresh = 0.0;
    double bytetrack_new_track_thresh = 0.0;
    double bytetrack_match_thresh = 0.0;
    uint32_t bytetrack_track_buffer_frames = 0;
    SubjectLockMode subject_lock_mode = SubjectLockMode::Off;
    PoseFramingMode pose_framing_mode = PoseFramingMode::Off;
    PoseModelQuality pose_model_quality = PoseModelQuality::Yolo26nPoseExperimental;
    std::string pose_model_path;
    uint32_t pose_interval_ms = 300;
};

inline AutoFramingSettings default_settings() { return {}; }

struct UserPresetDefinition {
    const char* id;
    bool auto_framing_enabled;
    ModelFamily model_family;
    DetectorModelQuality detector_model_quality;
    TrackingAlgorithm tracking_algorithm;
    TrackingMode tracking_mode;
    FramingPreset framing_preset;
    TrackingSensitivity tracking_sensitivity;
    double tracking_speed;
    double min_zoom;
    double max_zoom;
    uint32_t detection_interval_ms;
    double detector_score_floor;
    double detection_confidence;
    PoseFramingMode pose_framing_mode = PoseFramingMode::Off;
    PoseModelQuality pose_model_quality = PoseModelQuality::Yolo26nPoseExperimental;
    uint32_t pose_interval_ms = 300;
};

inline constexpr const char* public_default_user_preset_id = "presenter_smooth";
inline constexpr const char* private_lab_default_user_preset_id = "presenter_yolo26s_lab";

inline constexpr UserPresetDefinition user_presets[] = {
    {public_default_user_preset_id, true, ModelFamily::YoloX, DetectorModelQuality::BalancedTiny,
     TrackingAlgorithm::ByteTrack, TrackingMode::Presenter, FramingPreset::Headroom, TrackingSensitivity::Balanced,
     0.32, 1.0, 2.4, 150, 0.05, 0.30},
    {"presenter_yolo26s_lab", true, ModelFamily::YoloExperimental, DetectorModelQuality::Yolo26sExperimental,
     TrackingAlgorithm::ByteTrack, TrackingMode::Presenter, FramingPreset::Headroom, TrackingSensitivity::Balanced,
     0.32, 1.0, 2.4, 150, 0.30, 0.30},
    {"presenter_yolo26m_accuracy_lab", true, ModelFamily::YoloExperimental, DetectorModelQuality::Yolo26mExperimental,
     TrackingAlgorithm::ByteTrack, TrackingMode::Presenter, FramingPreset::Headroom, TrackingSensitivity::Balanced,
     0.28, 1.0, 2.4, 280, 0.25, 0.30},
    {"presenter_pose_lab", true, ModelFamily::YoloExperimental, DetectorModelQuality::Yolo26sExperimental,
     TrackingAlgorithm::ByteTrack, TrackingMode::Presenter, FramingPreset::Headroom, TrackingSensitivity::Balanced,
     0.31, 1.0, 2.4, 150, 0.30, 0.30, PoseFramingMode::Auto, PoseModelQuality::Yolo26nPoseExperimental, 300},
    {"presenter_fast", true, ModelFamily::YoloX, DetectorModelQuality::BalancedTiny, TrackingAlgorithm::ByteTrack,
     TrackingMode::Presenter, FramingPreset::Tight, TrackingSensitivity::Balanced, 0.62, 1.0, 3.2, 80, 0.06, 0.30},
    {"group", true, ModelFamily::YoloX, DetectorModelQuality::BalancedTiny, TrackingAlgorithm::ByteTrack,
     TrackingMode::Group, FramingPreset::FullBody, TrackingSensitivity::Persistent, 0.35, 1.0, 1.8, 150, 0.05, 0.30},
    {"accurate_slower", true, ModelFamily::YoloX, DetectorModelQuality::AccurateSmall, TrackingAlgorithm::ByteTrack,
     TrackingMode::Presenter, FramingPreset::Headroom, TrackingSensitivity::Balanced, 0.28, 1.0, 2.4, 300, 0.05, 0.30},
    {"low_cpu", true, ModelFamily::YoloX, DetectorModelQuality::BalancedTiny, TrackingAlgorithm::ByteTrack,
     TrackingMode::Presenter, FramingPreset::Balanced, TrackingSensitivity::Conservative, 0.25, 1.0, 2.0, 350, 0.08,
     0.35},
};

inline bool is_private_lab_user_preset(std::string_view id) {
    return id == private_lab_default_user_preset_id || id == "presenter_yolo26m_accuracy_lab" ||
           id == "presenter_pose_lab";
}

inline const UserPresetDefinition& user_preset_for_id(const char* id, bool private_lab = true) {
    if (id == nullptr || (!private_lab && is_private_lab_user_preset(id))) {
        return user_presets[0];
    }
    for (const UserPresetDefinition& preset : user_presets) {
        if (std::strcmp(id, preset.id) == 0) {
            return preset;
        }
    }
    return user_presets[0];
}

inline TrackingAlgorithm tracking_algorithm_from_string(const char* value) {
    if (value != nullptr && std::strcmp(value, "simple_iou") == 0) {
        return TrackingAlgorithm::SimpleIou;
    }
    return TrackingAlgorithm::ByteTrack;
}

inline const char* tracking_algorithm_to_string(TrackingAlgorithm algorithm) {
    return algorithm == TrackingAlgorithm::SimpleIou ? "simple_iou" : "bytetrack";
}

inline TrackingSensitivity tracking_sensitivity_from_string(const char* value) {
    if (value != nullptr && std::strcmp(value, "conservative") == 0) {
        return TrackingSensitivity::Conservative;
    }
    if (value != nullptr && std::strcmp(value, "persistent") == 0) {
        return TrackingSensitivity::Persistent;
    }
    return TrackingSensitivity::Balanced;
}

inline const char* tracking_sensitivity_to_string(TrackingSensitivity sensitivity) {
    switch (sensitivity) {
    case TrackingSensitivity::Conservative:
        return "conservative";
    case TrackingSensitivity::Persistent:
        return "persistent";
    case TrackingSensitivity::Balanced:
    default:
        return "balanced";
    }
}

inline FramingPreset framing_preset_from_string(const char* value) {
    if (value == nullptr) {
        return FramingPreset::Balanced;
    }
    if (std::strcmp(value, "tight") == 0) {
        return FramingPreset::Tight;
    }
    if (std::strcmp(value, "headroom") == 0) {
        return FramingPreset::Headroom;
    }
    if (std::strcmp(value, "full_body") == 0) {
        return FramingPreset::FullBody;
    }
    return FramingPreset::Balanced;
}

inline const char* framing_preset_to_string(FramingPreset preset) {
    switch (preset) {
    case FramingPreset::Tight:
        return "tight";
    case FramingPreset::Headroom:
        return "headroom";
    case FramingPreset::FullBody:
        return "full_body";
    case FramingPreset::Balanced:
    default:
        return "balanced";
    }
}

inline TrackingMode tracking_mode_from_string(const char* value) {
    if (value != nullptr && std::strcmp(value, "group") == 0) {
        return TrackingMode::Group;
    }
    return TrackingMode::Presenter;
}

inline const char* tracking_mode_to_string(TrackingMode mode) {
    return mode == TrackingMode::Group ? "group" : "presenter";
}

inline DetectorBackend detector_backend_from_string(const char* value) {
    if (value != nullptr && std::strcmp(value, "onnxruntime_cpu") == 0) {
        return DetectorBackend::OnnxRuntimeCpu;
    }
    if (value != nullptr && std::strcmp(value, "onnxruntime_directml") == 0) {
        return DetectorBackend::OnnxRuntimeDirectMl;
    }
    return DetectorBackend::Mock;
}

inline const char* detector_backend_to_string(DetectorBackend backend) {
    switch (backend) {
    case DetectorBackend::OnnxRuntimeCpu:
        return "onnxruntime_cpu";
    case DetectorBackend::OnnxRuntimeDirectMl:
        return "onnxruntime_directml";
    case DetectorBackend::Mock:
    default:
        return "mock";
    }
}

inline bool detector_backend_uses_onnx(DetectorBackend backend) {
    return backend == DetectorBackend::OnnxRuntimeCpu || backend == DetectorBackend::OnnxRuntimeDirectMl;
}

inline const char* detector_backend_display(DetectorBackend backend) {
    switch (backend) {
    case DetectorBackend::OnnxRuntimeCpu:
        return "ONNX Runtime CPU";
    case DetectorBackend::OnnxRuntimeDirectMl:
        return "ONNX Runtime DirectML (Experimental)";
    case DetectorBackend::Mock:
    default:
        return "Mock";
    }
}

inline ModelFamily model_family_from_string(const char* value) {
    if (value != nullptr && std::strcmp(value, "yolo_experimental") == 0) {
        return ModelFamily::YoloExperimental;
    }
    return ModelFamily::YoloX;
}

inline const char* model_family_to_string(ModelFamily family) {
    return family == ModelFamily::YoloExperimental ? "yolo_experimental" : "yolox";
}

inline const char* model_family_display(ModelFamily family) {
    return family == ModelFamily::YoloExperimental ? "YOLO / YOLO26 Experimental" : "YOLOX";
}

inline DetectorModelQuality detector_model_quality_from_string(const char* value) {
    if (value != nullptr && std::strcmp(value, "fast_nano") == 0) {
        return DetectorModelQuality::FastNano;
    }
    if (value != nullptr && std::strcmp(value, "accurate_small") == 0) {
        return DetectorModelQuality::AccurateSmall;
    }
    if (value != nullptr && std::strcmp(value, "custom") == 0) {
        return DetectorModelQuality::Custom;
    }
    if (value != nullptr && std::strcmp(value, "yolo26s_experimental") == 0) {
        return DetectorModelQuality::Yolo26sExperimental;
    }
    if (value != nullptr && std::strcmp(value, "yolo26m_experimental") == 0) {
        return DetectorModelQuality::Yolo26mExperimental;
    }
    if (value != nullptr && std::strcmp(value, "custom_yolo") == 0) {
        return DetectorModelQuality::CustomYolo;
    }
    return DetectorModelQuality::BalancedTiny;
}

inline const char* detector_model_quality_to_string(DetectorModelQuality quality) {
    switch (quality) {
    case DetectorModelQuality::FastNano:
        return "fast_nano";
    case DetectorModelQuality::AccurateSmall:
        return "accurate_small";
    case DetectorModelQuality::Custom:
        return "custom";
    case DetectorModelQuality::Yolo26sExperimental:
        return "yolo26s_experimental";
    case DetectorModelQuality::Yolo26mExperimental:
        return "yolo26m_experimental";
    case DetectorModelQuality::CustomYolo:
        return "custom_yolo";
    case DetectorModelQuality::BalancedTiny:
    default:
        return "balanced_tiny";
    }
}

inline bool detector_model_quality_is_yolox(DetectorModelQuality quality) {
    return quality == DetectorModelQuality::FastNano || quality == DetectorModelQuality::BalancedTiny ||
           quality == DetectorModelQuality::AccurateSmall || quality == DetectorModelQuality::Custom;
}

inline bool detector_model_quality_is_yolo_experimental(DetectorModelQuality quality) {
    return quality == DetectorModelQuality::Yolo26sExperimental ||
           quality == DetectorModelQuality::Yolo26mExperimental || quality == DetectorModelQuality::CustomYolo;
}

inline DetectorModelQuality default_model_quality_for_family(ModelFamily family) {
    return family == ModelFamily::YoloExperimental ? DetectorModelQuality::Yolo26sExperimental
                                                   : DetectorModelQuality::BalancedTiny;
}

inline DetectorModelQuality sanitize_model_quality_for_family(ModelFamily family, DetectorModelQuality quality) {
    if (family == ModelFamily::YoloExperimental) {
        return detector_model_quality_is_yolo_experimental(quality) ? quality
                                                                    : DetectorModelQuality::Yolo26sExperimental;
    }
    return detector_model_quality_is_yolox(quality) ? quality : DetectorModelQuality::BalancedTiny;
}

inline bool detector_model_quality_uses_custom_path(DetectorModelQuality quality) {
    return quality == DetectorModelQuality::Custom || quality == DetectorModelQuality::CustomYolo;
}

inline std::string detector_signature_for_settings(const AutoFramingSettings& settings,
                                                   const std::string& resolved_model_path) {
    std::string signature = detector_backend_to_string(settings.detector_backend);
    if (detector_backend_uses_onnx(settings.detector_backend)) {
        signature += "|";
        signature += model_family_to_string(settings.model_family);
        signature += "|";
        signature += detector_model_quality_to_string(settings.detector_model_quality);
        signature += "|";
        signature += resolved_model_path;
        signature += "|";
        // YOLO26 + ByteTrack intentionally has a lower detector candidate floor;
        // the tracker, rather than postprocessing, decides continuation/new IDs.
        const float candidate_floor =
            settings.model_family == ModelFamily::YoloExperimental &&
                    settings.tracking_algorithm == TrackingAlgorithm::ByteTrack
                ? static_cast<float>(yolo26_bytetrack_detector_candidate_floor)
                : static_cast<float>(settings.tracking_algorithm == TrackingAlgorithm::ByteTrack
                                         ? settings.detector_score_floor
                                         : settings.detection_confidence);
        signature += std::to_string(candidate_floor);
        signature += "|";
        signature += std::to_string(settings.nms_threshold);
    }
    return signature;
}

inline float detector_candidate_floor_for_settings(const AutoFramingSettings& settings) {
    if (settings.model_family == ModelFamily::YoloExperimental &&
        settings.tracking_algorithm == TrackingAlgorithm::ByteTrack) {
        return static_cast<float>(yolo26_bytetrack_detector_candidate_floor);
    }
    return static_cast<float>(settings.tracking_algorithm == TrackingAlgorithm::ByteTrack
                                  ? settings.detector_score_floor
                                  : settings.detection_confidence);
}

inline const char* detector_model_filename(DetectorModelQuality quality) {
    switch (quality) {
    case DetectorModelQuality::FastNano:
        return "yolox_nano.onnx";
    case DetectorModelQuality::AccurateSmall:
        return "yolox_s.onnx";
    case DetectorModelQuality::Yolo26sExperimental:
        return "yolo26s.onnx";
    case DetectorModelQuality::Yolo26mExperimental:
        return "yolo26m.onnx";
    case DetectorModelQuality::BalancedTiny:
    case DetectorModelQuality::Custom:
    case DetectorModelQuality::CustomYolo:
    default:
        return "yolox_tiny.onnx";
    }
}

inline std::string detector_model_missing_detail(ModelFamily family, DetectorModelQuality quality) {
    if (family == ModelFamily::YoloExperimental && quality == DetectorModelQuality::Yolo26sExperimental) {
        return "YOLO26s model file was not found. Run scripts/download_yolo26_model.ps1 -Model yolo26s first.";
    }
    if (family == ModelFamily::YoloExperimental && quality == DetectorModelQuality::Yolo26mExperimental) {
        return "YOLO26m model file was not found. Run scripts/download_yolo26_model.ps1 -Model yolo26m first.";
    }
    return std::string(detector_model_quality_to_string(quality)) + " model file was not found.";
}

inline const char* detector_model_quality_display(DetectorModelQuality quality) {
    switch (quality) {
    case DetectorModelQuality::FastNano:
        return "Fast - YOLOX-Nano";
    case DetectorModelQuality::AccurateSmall:
        return "Accurate / Slower - YOLOX-S";
    case DetectorModelQuality::Custom:
        return "Custom ONNX";
    case DetectorModelQuality::Yolo26sExperimental:
        return "YOLO26s Experimental";
    case DetectorModelQuality::Yolo26mExperimental:
        return "YOLO26m Experimental";
    case DetectorModelQuality::CustomYolo:
        return "Custom YOLO ONNX";
    case DetectorModelQuality::BalancedTiny:
    default:
        return "Balanced - YOLOX-Tiny";
    }
}

// Model warning lines contain file names only.
inline std::string detector_model_missing_log(unsigned long long generation, ModelFamily family,
                                              DetectorModelQuality quality) {
    const std::string prefix =
        "[obs-auto-framing] detector model missing for generation=" + std::to_string(generation) +
        " model_family=" + model_family_display(family) + " model_variant=" + detector_model_quality_display(quality);
    if (detector_model_quality_uses_custom_path(quality)) {
        return prefix + " model_file=custom path; person detection is off until the Custom Model Path points to an "
                        "existing file or another model is chosen";
    }
    return prefix + " model_file=" + detector_model_filename(quality) +
           "; person detection is off until this file is in the plugin's models folder or another model is chosen";
}

inline std::string detector_unavailable_log(unsigned long long generation, DetectorBackend backend, ModelFamily family,
                                            DetectorModelQuality quality) {
    return "[obs-auto-framing] detector unavailable for generation=" + std::to_string(generation) +
           " backend=" + detector_backend_display(backend) + " model_family=" + model_family_display(family) +
           " model_variant=" + detector_model_quality_display(quality) + "; the error is logged above";
}

inline SubjectLockMode subject_lock_mode_from_string(const char* value) {
    if (value != nullptr && std::strcmp(value, "auto_lock_first_subject") == 0) {
        return SubjectLockMode::AutoLockFirstSubject;
    }
    if (value != nullptr && std::strcmp(value, "manual") == 0) {
        return SubjectLockMode::Manual;
    }
    return SubjectLockMode::Off;
}

inline const char* subject_lock_mode_to_string(SubjectLockMode mode) {
    switch (mode) {
    case SubjectLockMode::AutoLockFirstSubject:
        return "auto_lock_first_subject";
    case SubjectLockMode::Manual:
        return "manual";
    case SubjectLockMode::Off:
    default:
        return "off";
    }
}

// New filters start with Lock Current Person. Every save writes subject_lock_default_revision, so a filter loaded
// without it was saved before this default existed; if it never saved a Subject Lock mode, it keeps the Off it used.
inline constexpr SubjectLockMode subject_lock_mode_for_new_filters = SubjectLockMode::AutoLockFirstSubject;
inline constexpr long long current_subject_lock_default_revision = 1;

inline bool loaded_filter_keeps_lock_off(bool has_default_revision, bool has_saved_lock_mode) {
    return !has_default_revision && !has_saved_lock_mode;
}

inline PoseFramingMode pose_framing_mode_from_string(const char* value) {
    return value != nullptr && std::strcmp(value, "auto") == 0 ? PoseFramingMode::Auto : PoseFramingMode::Off;
}

inline const char* pose_framing_mode_to_string(PoseFramingMode mode) {
    return mode == PoseFramingMode::Auto ? "auto" : "off";
}

inline PoseModelQuality pose_model_quality_from_string(const char* value) {
    return value != nullptr && std::strcmp(value, "custom_pose_onnx") == 0 ? PoseModelQuality::CustomPoseOnnx
                                                                           : PoseModelQuality::Yolo26nPoseExperimental;
}

inline const char* pose_model_quality_to_string(PoseModelQuality quality) {
    return quality == PoseModelQuality::CustomPoseOnnx ? "custom_pose_onnx" : "yolo26n_pose_experimental";
}

inline bool pose_model_quality_uses_custom_path(PoseModelQuality quality) {
    return quality == PoseModelQuality::CustomPoseOnnx;
}

inline const char* pose_model_filename(PoseModelQuality quality) {
    return quality == PoseModelQuality::CustomPoseOnnx ? "" : "yolo26n-pose.onnx";
}

inline std::string pose_model_missing_detail() {
    return "YOLO26n-pose model file was not found. Run scripts/download_yolo26_pose_model.ps1 -Model yolo26n-pose.";
}

inline std::string pose_model_missing_log(unsigned long long generation, PoseModelQuality quality) {
    const std::string prefix = "[obs-auto-framing] pose model missing for generation=" + std::to_string(generation);
    if (pose_model_quality_uses_custom_path(quality)) {
        return prefix + " model_file=custom path; pose framing is off until the custom pose model path points to an "
                        "existing file";
    }
    return prefix + " model_file=" + pose_model_filename(quality) +
           "; pose framing is off until this file is in the plugin's models folder";
}

inline AutoFramingSettings sanitize_settings(AutoFramingSettings settings) {
    const AutoFramingSettings defaults;
    const auto clamp = [](double value, double fallback, double low, double high) {
        return std::clamp(std::isnan(value) ? fallback : value, low, high);
    };
    settings.tracking_speed = clamp(settings.tracking_speed, defaults.tracking_speed, 0.01, 1.0);
    settings.max_zoom = clamp(settings.max_zoom, defaults.max_zoom, 1.0, 8.0);
    settings.min_zoom = clamp(settings.min_zoom, defaults.min_zoom, 1.0, settings.max_zoom);
    settings.detection_interval_ms = std::clamp<uint32_t>(settings.detection_interval_ms, 16, 2000);
    settings.pose_interval_ms = std::clamp<uint32_t>(settings.pose_interval_ms, 100, 2000);
    settings.dead_zone = clamp(settings.dead_zone, defaults.dead_zone, 0.0, 0.45);
    settings.detection_confidence = clamp(settings.detection_confidence, defaults.detection_confidence, 0.01, 0.99);
    settings.detector_score_floor = clamp(settings.detector_score_floor, defaults.detector_score_floor, 0.01, 0.99);
    settings.nms_threshold = clamp(settings.nms_threshold, defaults.nms_threshold, 0.05, 0.95);
    settings.detector_model_quality =
        sanitize_model_quality_for_family(settings.model_family, settings.detector_model_quality);
    settings.bytetrack_track_high_thresh =
        clamp(settings.bytetrack_track_high_thresh, defaults.bytetrack_track_high_thresh, 0.0, 0.99);
    settings.bytetrack_track_low_thresh =
        clamp(settings.bytetrack_track_low_thresh, defaults.bytetrack_track_low_thresh, 0.0, 0.99);
    settings.bytetrack_new_track_thresh =
        clamp(settings.bytetrack_new_track_thresh, defaults.bytetrack_new_track_thresh, 0.0, 0.99);
    settings.bytetrack_match_thresh =
        clamp(settings.bytetrack_match_thresh, defaults.bytetrack_match_thresh, 0.0, 0.99);
    settings.bytetrack_track_buffer_frames = std::min<uint32_t>(settings.bytetrack_track_buffer_frames, 600);
    return settings;
}

inline AutoFramingSettings apply_user_preset_to_settings(AutoFramingSettings settings,
                                                         const UserPresetDefinition& preset) {
    settings.auto_framing_enabled = preset.auto_framing_enabled;
    settings.model_family = preset.model_family;
    settings.detector_model_quality = preset.detector_model_quality;
    settings.model_path.clear();
    settings.tracking_algorithm = preset.tracking_algorithm;
    settings.tracking_mode = preset.tracking_mode;
    settings.framing_preset = preset.framing_preset;
    settings.tracking_sensitivity = preset.tracking_sensitivity;
    settings.tracking_speed = preset.tracking_speed;
    settings.min_zoom = preset.min_zoom;
    settings.max_zoom = preset.max_zoom;
    settings.detection_interval_ms = preset.detection_interval_ms;
    settings.detector_score_floor = preset.detector_score_floor;
    settings.detection_confidence = preset.detection_confidence;
    settings.pose_framing_mode = preset.pose_framing_mode;
    settings.pose_model_quality = preset.pose_model_quality;
    settings.pose_model_path.clear();
    settings.pose_interval_ms = preset.pose_interval_ms;
    settings.bytetrack_track_high_thresh = 0.0;
    settings.bytetrack_track_low_thresh = 0.0;
    settings.bytetrack_new_track_thresh = 0.0;
    settings.bytetrack_match_thresh = 0.0;
    settings.bytetrack_track_buffer_frames = 0;
    return sanitize_settings(settings);
}

struct ChannelSettingChange {
    const char* key;
    std::string original;
    std::string replacement;
};

struct ChannelSettings {
    AutoFramingSettings settings;
    std::string preset_id;
    bool preset_replaced = false;
    std::vector<ChannelSettingChange> changes;

    bool changed() const { return !changes.empty(); }
};

inline ChannelSettings normalize_channel_settings(const AutoFramingSettings& input, std::string_view saved_preset_id,
                                                  bool private_lab) {
    ChannelSettings result{input, std::string(saved_preset_id), false, {}};
    if (private_lab) {
        return result;
    }

    const auto record = [&result](const char* key, std::string_view original, std::string_view replacement) {
        if (original != replacement) {
            result.changes.push_back({key, std::string(original), std::string(replacement)});
        }
    };
    const auto record_number = [&record](const char* key, auto original, auto replacement) {
        if (original != replacement) {
            char original_text[64];
            char replacement_text[64];
            const auto original_end = std::to_chars(original_text, original_text + sizeof(original_text), original);
            const auto replacement_end =
                std::to_chars(replacement_text, replacement_text + sizeof(replacement_text), replacement);
            record(key, std::string_view(original_text, original_end.ptr - original_text),
                   std::string_view(replacement_text, replacement_end.ptr - replacement_text));
        }
    };

    AutoFramingSettings& output = result.settings;
    result.preset_replaced = is_private_lab_user_preset(saved_preset_id);
    if (result.preset_replaced) {
        const auto& preset = user_preset_for_id(public_default_user_preset_id, private_lab);
        output = apply_user_preset_to_settings(input, preset);
        result.preset_id = preset.id;
        record(setting_keys::user_preset, saved_preset_id, result.preset_id);
        record(setting_keys::auto_framing_enabled, input.auto_framing_enabled ? "true" : "false",
               output.auto_framing_enabled ? "true" : "false");
        record(setting_keys::tracking_algorithm, tracking_algorithm_to_string(input.tracking_algorithm),
               tracking_algorithm_to_string(output.tracking_algorithm));
        record(setting_keys::tracking_mode, tracking_mode_to_string(input.tracking_mode),
               tracking_mode_to_string(output.tracking_mode));
        record(setting_keys::framing_preset, framing_preset_to_string(input.framing_preset),
               framing_preset_to_string(output.framing_preset));
        record(setting_keys::tracking_sensitivity, tracking_sensitivity_to_string(input.tracking_sensitivity),
               tracking_sensitivity_to_string(output.tracking_sensitivity));
        record_number(setting_keys::tracking_speed, input.tracking_speed, output.tracking_speed);
        record_number(setting_keys::min_zoom, input.min_zoom, output.min_zoom);
        record_number(setting_keys::max_zoom, input.max_zoom, output.max_zoom);
        record_number(setting_keys::detection_interval_ms, input.detection_interval_ms, output.detection_interval_ms);
        record_number(setting_keys::detector_score_floor, input.detector_score_floor, output.detector_score_floor);
        record_number(setting_keys::detection_confidence, input.detection_confidence, output.detection_confidence);
        record(setting_keys::pose_model_quality, pose_model_quality_to_string(input.pose_model_quality),
               pose_model_quality_to_string(output.pose_model_quality));
        record(setting_keys::pose_model_path, input.pose_model_path, output.pose_model_path);
        record_number(setting_keys::pose_interval_ms, input.pose_interval_ms, output.pose_interval_ms);
        record_number(setting_keys::bytetrack_track_high_thresh, input.bytetrack_track_high_thresh,
                      output.bytetrack_track_high_thresh);
        record_number(setting_keys::bytetrack_track_low_thresh, input.bytetrack_track_low_thresh,
                      output.bytetrack_track_low_thresh);
        record_number(setting_keys::bytetrack_new_track_thresh, input.bytetrack_new_track_thresh,
                      output.bytetrack_new_track_thresh);
        record_number(setting_keys::bytetrack_match_thresh, input.bytetrack_match_thresh,
                      output.bytetrack_match_thresh);
        record_number(setting_keys::bytetrack_track_buffer_frames, input.bytetrack_track_buffer_frames,
                      output.bytetrack_track_buffer_frames);
    } else {
        if (input.model_family == ModelFamily::YoloExperimental ||
            detector_model_quality_is_yolo_experimental(input.detector_model_quality)) {
            output.model_family = ModelFamily::YoloX;
            output.detector_model_quality = DetectorModelQuality::BalancedTiny;
            if (input.detector_model_quality == DetectorModelQuality::CustomYolo) {
                output.model_path.clear();
            }
        }
        output.pose_framing_mode = PoseFramingMode::Off;
    }

    record(setting_keys::model_family, model_family_to_string(input.model_family),
           model_family_to_string(output.model_family));
    record(setting_keys::detector_model_quality, detector_model_quality_to_string(input.detector_model_quality),
           detector_model_quality_to_string(output.detector_model_quality));
    record(setting_keys::model_path, input.model_path, output.model_path);
    record(setting_keys::pose_framing_mode, pose_framing_mode_to_string(input.pose_framing_mode),
           pose_framing_mode_to_string(output.pose_framing_mode));
    return result;
}

} // namespace autoframing
