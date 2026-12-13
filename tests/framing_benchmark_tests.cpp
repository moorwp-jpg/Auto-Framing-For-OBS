#include "benchmark.hpp"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using autoframing::Detection;
using autoframing::Rect;
using autoframing::benchmark::DetectionFrame;
using autoframing::benchmark::EvaluatedFrame;
using autoframing::benchmark::EvaluationConfig;
using autoframing::benchmark::EvaluationResult;
using autoframing::benchmark::GroundTruthSample;

namespace {

int failures = 0;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

GroundTruthSample truth(int64_t timestamp_ms, const std::string& id, bool target, bool visible, Rect box,
                        float head_x = -1.0f, float head_y = -1.0f) {
    GroundTruthSample sample;
    sample.timestamp_ms = timestamp_ms;
    sample.person_id = id;
    sample.is_target = target;
    sample.visible = visible;
    sample.box = box;
    if (head_x >= 0.0f && head_y >= 0.0f) {
        sample.head_x = head_x;
        sample.head_y = head_y;
    }
    return sample;
}

DetectionFrame detections(int64_t timestamp_ms, std::initializer_list<Detection> values) {
    DetectionFrame frame;
    frame.timestamp_ms = timestamp_ms;
    frame.detections.assign(values.begin(), values.end());
    return frame;
}

Detection person(float x, float y, float width, float height, float confidence = 0.95f) {
    return {{x, y, width, height}, confidence, 0};
}

EvaluationConfig base_config(int64_t duration_ms) {
    EvaluationConfig config;
    config.source_size = {1920.0f, 1080.0f};
    config.nominal_fps = 30.0;
    config.duration_ms = duration_ms;
    config.intended_presenter_id = "presenter";
    config.settings = autoframing::benchmark::settings_for_preset("presenter_smooth");
    config.lock_ranges = {{0, duration_ms}};
    return config;
}

const EvaluatedFrame* frame_at(const EvaluationResult& result, int64_t timestamp_ms) {
    for (const auto& frame : result.frames) {
        if (frame.timestamp_ms == timestamp_ms)
            return &frame;
    }
    return nullptr;
}

void stable_presenter_has_full_coverage() {
    std::vector<GroundTruthSample> gt = {
        truth(0, "presenter", true, true, {760, 180, 400, 720}, 960, 260),
        truth(1000, "presenter", true, true, {760, 180, 400, 720}, 960, 260),
    };
    std::vector<DetectionFrame> trace;
    trace.push_back(detections(0, {person(762, 182, 398, 718)}));
    trace.push_back(detections(250, {person(761, 181, 399, 719)}));
    trace.push_back(detections(500, {person(760, 180, 400, 720)}));
    trace.push_back(detections(750, {person(759, 179, 401, 721)}));
    trace.push_back(detections(1000, {person(760, 180, 400, 720)}));
    auto config = base_config(1000);
    config.stationary_ranges = {{0, 1000}};
    const auto result = autoframing::benchmark::evaluate(config, gt, trace);
    expect(result.metrics.target_coverage > 0.99, "stable presenter should have near-perfect target coverage");
    expect(result.metrics.track_loss_count == 0, "stable presenter should not report a track loss");
    expect(result.metrics.unwanted_subject_switch_count == 0, "stable presenter should not switch subjects");
    expect(result.metrics.successful_reacquisition_count == 0,
           "initial presenter acquisition must not be counted as reacquisition");
    expect(result.metrics.stationary_direction_reversal_count <= 1,
           "stable presenter should not generate repeated camera hunting reversals");
}

void short_detection_gap_is_survived() {
    std::vector<GroundTruthSample> gt = {
        truth(0, "presenter", true, true, {700, 180, 400, 720}),
        truth(1200, "presenter", true, true, {820, 180, 400, 720}),
    };
    std::vector<DetectionFrame> trace = {
        detections(0, {person(700, 180, 400, 720)}),
        detections(300, {person(730, 180, 400, 720)}),
        detections(600, {}),
        detections(900, {person(790, 180, 400, 720)}),
        detections(1200, {person(820, 180, 400, 720)}),
    };
    const auto result = autoframing::benchmark::evaluate(base_config(1200), gt, trace);
    expect(result.metrics.track_loss_count == 0, "short gap inside ByteTrack hold should not count as a loss");
    expect(result.metrics.target_coverage > 0.90, "short gap should retain presenter coverage");
}

void long_visible_detection_failure_counts_loss() {
    std::vector<GroundTruthSample> gt = {
        truth(0, "presenter", true, true, {760, 180, 400, 720}),
        truth(1400, "presenter", true, true, {760, 180, 400, 720}),
    };
    std::vector<DetectionFrame> trace;
    trace.push_back(detections(0, {person(760, 180, 400, 720)}));
    for (int64_t timestamp = 100; timestamp <= 1400; timestamp += 100)
        trace.push_back(detections(timestamp, {}));

    auto config = base_config(1400);
    config.settings.tracking_algorithm = autoframing::TrackingAlgorithm::SimpleIou;
    const auto result = autoframing::benchmark::evaluate(config, gt, trace);
    expect(result.metrics.track_loss_count >= 1,
           "a removed track while the presenter remains visible should count as a track loss");
}

void lock_prevents_distractor_takeover() {
    std::vector<GroundTruthSample> gt = {
        truth(0, "presenter", true, true, {480, 180, 380, 720}),
        truth(0, "distractor", false, true, {1150, 170, 430, 730}),
        truth(1000, "presenter", true, true, {900, 180, 380, 720}),
        truth(1000, "distractor", false, true, {650, 170, 430, 730}),
    };
    std::vector<DetectionFrame> trace = {
        detections(0, {person(480, 180, 380, 720, 0.96f), person(1150, 170, 430, 730, 0.90f)}),
        detections(250, {person(585, 180, 380, 720, 0.93f), person(1025, 170, 430, 730, 0.98f)}),
        detections(500, {person(690, 180, 380, 720, 0.91f), person(900, 170, 430, 730, 0.99f)}),
        detections(750, {person(795, 180, 380, 720, 0.92f), person(775, 170, 430, 730, 0.99f)}),
        detections(1000, {person(900, 180, 380, 720, 0.94f), person(650, 170, 430, 730, 0.99f)}),
    };
    const auto result = autoframing::benchmark::evaluate(base_config(1000), gt, trace);
    expect(result.metrics.unwanted_subject_switch_count == 0,
           "lock-required replay should not let a higher-confidence distractor take over");
}

void sustained_distractor_takeover_counts_switch() {
    std::vector<GroundTruthSample> gt = {
        truth(0, "presenter", true, true, {430, 190, 320, 650}),
        truth(0, "distractor", false, true, {1120, 140, 520, 820}),
        truth(1200, "presenter", true, true, {430, 190, 320, 650}),
        truth(1200, "distractor", false, true, {1120, 140, 520, 820}),
    };
    std::vector<DetectionFrame> trace = {
        detections(0, {person(430, 190, 320, 650, 0.98f)}),
        detections(300, {person(430, 190, 320, 650, 0.70f), person(1120, 140, 520, 820, 0.99f)}),
        detections(600, {person(430, 190, 320, 650, 0.70f), person(1120, 140, 520, 820, 0.99f)}),
        detections(900, {person(430, 190, 320, 650, 0.70f), person(1120, 140, 520, 820, 0.99f)}),
        detections(1200, {person(430, 190, 320, 650, 0.70f), person(1120, 140, 520, 820, 0.99f)}),
    };
    auto config = base_config(1200);
    config.lock_ranges.clear();
    const auto result = autoframing::benchmark::evaluate(config, gt, trace);
    expect(result.metrics.unwanted_subject_switch_count >= 1,
           "a sustained non-target takeover should count as an unwanted subject switch");
}

void explicit_absence_produces_reacquisition_measurement() {
    std::vector<GroundTruthSample> gt = {
        truth(0, "presenter", true, true, {760, 180, 400, 720}),
        truth(400, "presenter", true, false, {}),
        truth(800, "presenter", true, true, {780, 180, 400, 720}),
        truth(1400, "presenter", true, true, {820, 180, 400, 720}),
    };
    std::vector<DetectionFrame> trace = {
        detections(0, {person(760, 180, 400, 720)}),
        detections(300, {person(765, 180, 400, 720)}),
        detections(500, {}),
        detections(700, {}),
        detections(900, {person(790, 180, 400, 720)}),
        detections(1200, {person(810, 180, 400, 720)}),
        detections(1400, {person(820, 180, 400, 720)}),
    };
    auto config = base_config(1400);
    config.thresholds.reacquisition_debounce_ms = 150;
    const auto result = autoframing::benchmark::evaluate(config, gt, trace);
    expect(result.metrics.successful_reacquisition_count >= 1,
           "presenter return should create a successful reacquisition measurement");
    expect(result.metrics.incorrect_reacquisition_count == 0,
           "single-presenter return should not create an incorrect reacquisition");
}

void sparse_visibility_boundaries_are_not_interpolated_through_absence() {
    std::vector<GroundTruthSample> gt = {
        truth(0, "presenter", true, true, {700, 180, 400, 720}),
        truth(400, "presenter", true, false, {}),
        truth(800, "presenter", true, true, {900, 180, 400, 720}),
    };
    std::vector<DetectionFrame> trace = {
        detections(0, {person(700, 180, 400, 720)}),
        detections(400, {}),
        detections(800, {person(900, 180, 400, 720)}),
    };
    const auto result = autoframing::benchmark::evaluate(base_config(800), gt, trace);
    const EvaluatedFrame* before_absence = frame_at(result, 200);
    const EvaluatedFrame* during_absence = frame_at(result, 600);
    expect(before_absence != nullptr && before_absence->target_visible,
           "sparse visible annotation should remain visible up to the explicit absence boundary");
    expect(during_absence != nullptr && !during_absence->target_visible,
           "ground truth must not interpolate visibility through an explicit absence segment");
}

void ambiguous_identity_is_reported_instead_of_forced() {
    std::vector<GroundTruthSample> gt = {
        truth(0, "presenter", true, true, {760, 180, 400, 720}),
        truth(0, "distractor", false, true, {760, 180, 400, 720}),
        truth(600, "presenter", true, true, {760, 180, 400, 720}),
        truth(600, "distractor", false, true, {760, 180, 400, 720}),
    };
    std::vector<DetectionFrame> trace = {
        detections(0, {person(760, 180, 400, 720)}),
        detections(300, {person(760, 180, 400, 720)}),
        detections(600, {person(760, 180, 400, 720)}),
    };
    auto config = base_config(600);
    config.lock_ranges.clear();
    const auto result = autoframing::benchmark::evaluate(config, gt, trace);
    expect(result.metrics.ambiguous_samples > 0, "equal ground-truth matches should be reported as ambiguous");
    expect(result.metrics.target_associated_samples == 0,
           "ambiguous identity samples must not be forced onto the intended presenter");
}

void full_frame_reference_produces_zero_composition_error() {
    auto first = truth(0, "presenter", true, true, {760, 180, 400, 720}, 960, 260);
    auto last = truth(600, "presenter", true, true, {760, 180, 400, 720}, 960, 260);
    first.reference_crop = Rect{0, 0, 1920, 1080};
    last.reference_crop = Rect{0, 0, 1920, 1080};
    std::vector<GroundTruthSample> gt = {first, last};
    std::vector<DetectionFrame> trace = {
        detections(0, {person(760, 180, 400, 720)}),
        detections(300, {person(760, 180, 400, 720)}),
        detections(600, {person(760, 180, 400, 720)}),
    };
    auto config = base_config(600);
    config.settings.min_zoom = 1.0;
    config.settings.max_zoom = 1.0;
    config.settings.tracking_speed = 1.0;
    config.settings.dead_zone = 0.0;
    const auto result = autoframing::benchmark::evaluate(config, gt, trace);
    expect(std::fabs(result.metrics.horizontal_target_error_mean) < 1e-6,
           "full-frame reference should have zero horizontal composition error");
    expect(std::fabs(result.metrics.headroom_error_mean) < 1e-6,
           "full-frame reference should have zero headroom error");
    expect(std::fabs(result.metrics.subject_size_error_mean) < 1e-6,
           "full-frame reference should have zero subject-size error");
    expect(result.metrics.partial_outside_fraction == 0.0, "full-frame reference should fully contain the presenter");
}

void oscillating_presenter_produces_motion_derivatives_and_reversals() {
    std::vector<GroundTruthSample> gt;
    std::vector<DetectionFrame> trace;
    for (int64_t timestamp = 0; timestamp <= 1500; timestamp += 300) {
        const float x = ((timestamp / 300) % 2 == 0) ? 720.0f : 800.0f;
        gt.push_back(truth(timestamp, "presenter", true, true, {x, 180, 400, 720}));
        trace.push_back(detections(timestamp, {person(x, 180, 400, 720)}));
    }
    auto config = base_config(1500);
    config.settings.tracking_algorithm = autoframing::TrackingAlgorithm::SimpleIou;
    config.settings.min_zoom = 2.0;
    config.settings.max_zoom = 2.0;
    config.settings.tracking_speed = 1.0;
    config.settings.dead_zone = 0.0;
    config.thresholds.direction_noise_deadband_normalized = 0.00001f;
    const auto result = autoframing::benchmark::evaluate(config, gt, trace);
    expect(result.metrics.total_crop_travel_normalized > 0.0, "moving presenter should produce nonzero crop travel");
    expect(result.metrics.center_velocity_p95 > 0.0, "moving presenter should produce nonzero crop velocity");
    expect(result.metrics.center_acceleration_p95 > 0.0, "oscillation should produce nonzero crop acceleration");
    expect(result.metrics.center_jerk_p95 > 0.0, "oscillation should produce nonzero crop jerk");
    expect(result.metrics.direction_reversal_count >= 1, "oscillation should produce at least one direction reversal");
}

void output_contract_is_stable() {
    namespace fs = std::filesystem;
    const auto output = fs::temp_directory_path() / "obs-auto-framing-p15-02-output-contract";
    std::error_code ignored;
    fs::remove_all(output, ignored);

    EvaluationResult result;
    result.frames.push_back({});
    result.metrics.evaluable_samples = 1;
    result.metrics.target_visible_samples = 1;
    result.metrics.target_associated_samples = 1;
    result.metrics.target_coverage = 1.0;
    const auto settings = autoframing::benchmark::settings_for_preset("presenter_smooth");
    autoframing::benchmark::write_evaluation_outputs(output.string(), result, "fixture", "presenter_smooth", settings);

    std::ifstream trace(output / "crop_trace.csv");
    std::string header;
    std::getline(trace, header);
    expect(header ==
               "timestamp_ms,selected_track_id,selected_x,selected_y,selected_width,selected_height,crop_x,crop_y,"
               "crop_width,crop_height,target_crop_x,target_crop_y,target_crop_width,target_crop_height,"
               "associated_person_id,target_visible,target_associated,ambiguous",
           "crop trace header must remain stable");

    std::ifstream metrics(output / "metrics.json");
    std::stringstream buffer;
    buffer << metrics.rdbuf();
    const std::string json = buffer.str();
    expect(json.find("\"evaluableSamples\": 1") != std::string::npos,
           "metrics output must record evaluable sample count");
    expect(json.find("\"ambiguousSamples\": 0") != std::string::npos,
           "metrics output must record ambiguous sample count");
    expect(json.find("\"targetCoverage\": 1.00000000") != std::string::npos,
           "metrics output must record target coverage");

    std::ifstream settings_stream(output / "settings.json");
    std::stringstream settings_buffer;
    settings_buffer << settings_stream.rdbuf();
    const std::string settings_json = settings_buffer.str();
    expect(settings_json.find("\"trackingSpeed\": 0.32000000") != std::string::npos,
           "settings output must record exact downstream behavior");
    expect(settings_json.find("\"poseFramingMode\": \"off\"") != std::string::npos,
           "settings output must record pose disabled");

    fs::remove_all(output, ignored);
}

} // namespace

int main() {
    stable_presenter_has_full_coverage();
    short_detection_gap_is_survived();
    long_visible_detection_failure_counts_loss();
    lock_prevents_distractor_takeover();
    sustained_distractor_takeover_counts_switch();
    explicit_absence_produces_reacquisition_measurement();
    sparse_visibility_boundaries_are_not_interpolated_through_absence();
    ambiguous_identity_is_reported_instead_of_forced();
    full_frame_reference_produces_zero_composition_error();
    oscillating_presenter_produces_motion_derivatives_and_reversals();
    output_contract_is_stable();
    if (failures != 0) {
        std::cerr << failures << " framing benchmark test(s) failed.\n";
        return EXIT_FAILURE;
    }
    std::cout << "framing benchmark tests passed.\n";
    return EXIT_SUCCESS;
}
