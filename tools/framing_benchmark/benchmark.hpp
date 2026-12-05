#pragma once

#include "crop_controller.hpp"
#include "detector.hpp"
#include "geometry.hpp"
#include "settings.hpp"
#include "tracker.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace autoframing::benchmark {

inline constexpr const char* evaluator_version = "p15-02-v1";

struct GroundTruthSample {
    int64_t timestamp_ms = 0;
    std::string person_id;
    bool is_target = false;
    bool visible = false;
    Rect box;
    std::optional<float> head_x;
    std::optional<float> head_y;
    std::optional<Rect> reference_crop;
};

struct DetectionFrame {
    int64_t timestamp_ms = 0;
    std::vector<Detection> detections;
    std::optional<double> inference_ms;
};

struct TimeRange {
    int64_t start_ms = 0;
    int64_t end_ms = 0;
};

struct Thresholds {
    float association_iou = 0.30f;
    float center_distance_normalized = 0.15f;
    float ambiguity_delta = 0.05f;
    uint32_t loss_debounce_ms = 250;
    uint32_t switch_debounce_ms = 250;
    uint32_t reacquisition_debounce_ms = 250;
    float containment_threshold = 0.95f;
    float head_boundary_margin_normalized = 0.08f;
    float direction_noise_deadband_normalized = 0.005f;
};

struct EvaluationConfig {
    Size source_size;
    double nominal_fps = 30.0;
    int64_t duration_ms = 0;
    std::string intended_presenter_id;
    AutoFramingSettings settings = default_settings();
    Thresholds thresholds;
    std::vector<TimeRange> lock_ranges;
    std::vector<TimeRange> stationary_ranges;
    std::vector<TimeRange> excluded_ranges;
};

struct AssociationResult {
    std::string person_id;
    float score = 0.0f;
    bool matched = false;
    bool ambiguous = false;
};

struct EvaluatedFrame {
    int64_t timestamp_ms = 0;
    int selected_track_id = -1;
    Rect selected_box;
    Rect crop;
    Rect target_crop;
    bool target_visible = false;
    bool target_associated = false;
    bool wrong_subject = false;
    bool ambiguous = false;
    std::string associated_person_id;
    std::optional<GroundTruthSample> target_truth;
};

struct EvaluationMetrics {
    uint64_t evaluable_samples = 0;
    uint64_t target_visible_samples = 0;
    uint64_t target_associated_samples = 0;
    uint64_t ambiguous_samples = 0;
    double target_coverage = 0.0;
    uint32_t track_loss_count = 0;
    uint32_t unwanted_subject_switch_count = 0;
    uint32_t successful_reacquisition_count = 0;
    uint32_t incorrect_reacquisition_count = 0;
    double reacquisition_latency_mean_ms = 0.0;
    double reacquisition_latency_p50_ms = 0.0;
    double reacquisition_latency_p95_ms = 0.0;
    double horizontal_target_error_mean = 0.0;
    double horizontal_target_error_p95 = 0.0;
    double headroom_error_mean = 0.0;
    double headroom_error_p95 = 0.0;
    double subject_size_error_mean = 0.0;
    double partial_outside_fraction = 0.0;
    double head_boundary_risk_fraction = 0.0;
    double total_crop_travel_normalized = 0.0;
    double stationary_crop_travel_normalized = 0.0;
    uint32_t direction_reversal_count = 0;
    uint32_t stationary_direction_reversal_count = 0;
    uint32_t zoom_oscillation_count = 0;
    double center_velocity_p95 = 0.0;
    double center_acceleration_p95 = 0.0;
    double center_jerk_p95 = 0.0;
    double target_crop_jump_p95_normalized = 0.0;
    double target_crop_jump_max_normalized = 0.0;
    double current_crop_jump_p95_normalized = 0.0;
    double current_crop_jump_max_normalized = 0.0;
};

struct EvaluationResult {
    std::vector<EvaluatedFrame> frames;
    EvaluationMetrics metrics;
};

std::vector<GroundTruthSample> read_ground_truth_csv(const std::string& path);
std::vector<DetectionFrame> read_detection_csv(const std::string& path);
AutoFramingSettings settings_for_preset(const std::string& preset_id);
EvaluationResult evaluate(const EvaluationConfig& config, const std::vector<GroundTruthSample>& ground_truth,
                          const std::vector<DetectionFrame>& detections);
void write_evaluation_outputs(const std::string& output_dir, const EvaluationResult& result,
                              const std::string& scenario_id, const std::string& preset_id,
                              const AutoFramingSettings& settings);

} // namespace autoframing::benchmark
