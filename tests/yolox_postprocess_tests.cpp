#include "yolox_postprocess.hpp"

#include "onnx_tensor_contract.hpp"

#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

using namespace autoframing;

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void require_near(float actual, float expected, float tolerance, const std::string& message) {
    if (std::fabs(actual - expected) > tolerance) {
        throw std::runtime_error(message + " actual=" + std::to_string(actual) +
                                 " expected=" + std::to_string(expected));
    }
}

YoloXPostprocessConfig test_config() {
    YoloXPostprocessConfig config;
    config.score_floor = 0.05f;
    config.nms_threshold = 0.45f;
    config.min_person_class_score = 0.20f;
    config.min_person_class_margin = 0.05f;
    config.require_person_best_class = false;
    return config;
}

LetterboxInfo identity_letterbox() {
    LetterboxInfo letterbox;
    letterbox.input_width = 416;
    letterbox.input_height = 416;
    letterbox.resized_width = 416;
    letterbox.resized_height = 416;
    letterbox.scale = 1.0f;
    letterbox.pad_x = 0.0f;
    letterbox.pad_y = 0.0f;
    return letterbox;
}

std::vector<float> row(float objectness, float person, float chair, float bottle) {
    return {
        340.0f, 208.0f, 96.0f, 180.0f, objectness, person, chair, bottle,
    };
}

std::vector<Detection> postprocess_one_row(const std::vector<float>& output, const YoloXPostprocessConfig& config) {
    return postprocess_yolox_person_detections(output.data(), 1, 8, output.size(), 416, 416, identity_letterbox(),
                                               {416.0f, 416.0f}, config);
}

void require_finite_detections(const std::vector<Detection>& detections, const std::string& message) {
    for (const Detection& detection : detections) {
        require(valid_detection(detection), message);
    }
}

void person_best_class_is_accepted() {
    const YoloXPostprocessConfig config = test_config();
    const std::vector<Detection> detections = postprocess_one_row(row(0.90f, 0.80f, 0.20f, 0.10f), config);

    require(detections.size() == 1, "person best class creates one detection");
    require(detections.front().class_id == 0, "postprocess keeps output as person class");
    require_near(detections.front().confidence, 0.72f, 0.001f, "confidence is objectness times person class score");
}

void non_person_best_class_rejects_weak_person_score() {
    const YoloXPostprocessConfig config = test_config();

    const std::vector<Detection> chair = postprocess_one_row(row(0.95f, 0.24f, 0.82f, 0.12f), config);
    require(chair.empty(), "chair best class rejects a weak person score even above score floor");

    const std::vector<Detection> bottle = postprocess_one_row(row(0.95f, 0.23f, 0.10f, 0.78f), config);
    require(bottle.empty(), "bottle best class rejects a weak person score even above score floor");
}

void person_near_best_class_only_within_margin() {
    YoloXPostprocessConfig config = test_config();
    config.min_person_class_margin = 0.05f;

    std::vector<Detection> detections = postprocess_one_row(row(0.90f, 0.70f, 0.73f, 0.10f), config);
    require(detections.size() == 1, "person near-best class is accepted within margin");

    detections = postprocess_one_row(row(0.90f, 0.70f, 0.78f, 0.10f), config);
    require(detections.empty(), "person near-best class is rejected outside margin");
}

void non_finite_rows_are_rejected() {
    const YoloXPostprocessConfig config = test_config();
    const std::vector<float> non_finite_values = {
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
    };

    for (size_t component = 0; component < 4; ++component) {
        for (const float value : non_finite_values) {
            std::vector<float> malformed = row(0.90f, 0.80f, 0.20f, 0.10f);
            malformed[component] = value;
            require(postprocess_one_row(malformed, config).empty(), "non-finite YOLOX box component is rejected");
        }
    }

    for (size_t component = 4; component < 8; ++component) {
        for (const float value : non_finite_values) {
            std::vector<float> malformed = row(0.90f, 0.80f, 0.20f, 0.10f);
            malformed[component] = value;
            require(postprocess_one_row(malformed, config).empty(), "non-finite YOLOX score is rejected");
        }
    }

    std::vector<float> overflowed_score =
        row(std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), 0.20f, 0.10f);
    require(postprocess_one_row(overflowed_score, config).empty(), "non-finite combined YOLOX confidence is rejected");
}

void malformed_rows_do_not_influence_layout_or_nms() {
    const YoloXPostprocessConfig config = test_config();
    constexpr size_t grid_rows = 3549;
    constexpr size_t valid_grid_row = 53;
    constexpr size_t malformed_grid_row = 52;
    std::vector<float> grid_output(grid_rows * 8, 0.0f);
    grid_output[valid_grid_row * 8 + 4] = 0.90f;
    grid_output[valid_grid_row * 8 + 5] = 0.80f;
    const std::vector<Detection> baseline = postprocess_yolox_person_detections(
        grid_output.data(), grid_rows, 8, grid_output.size(), 416, 416, identity_letterbox(), {416.0f, 416.0f}, config);
    require(baseline.size() == 1 && baseline.front().box.width == 8.0f,
            "finite grid-decoded YOLOX row uses the grid decoder");

    grid_output[malformed_grid_row * 8] = std::numeric_limits<float>::infinity();
    const std::vector<Detection> with_malformed_sample = postprocess_yolox_person_detections(
        grid_output.data(), grid_rows, 8, grid_output.size(), 416, 416, identity_letterbox(), {416.0f, 416.0f}, config);
    require(with_malformed_sample.size() == 1 && with_malformed_sample.front().box.width == baseline.front().box.width,
            "malformed sample cannot change YOLOX decoded-layout selection");

    const std::vector<float> output = {
        340.0f, 208.0f, 96.0f,  180.0f, 0.90f, 0.80f, 0.20f, 0.10f,  std::numeric_limits<float>::quiet_NaN(),
        208.0f, 96.0f,  180.0f, 0.90f,  0.80f, 0.20f, 0.10f, 342.0f, 210.0f,
        96.0f,  180.0f, 0.80f,  0.80f,  0.20f, 0.10f,
    };
    const std::vector<Detection> detections = postprocess_yolox_person_detections(
        output.data(), 3, 8, output.size(), 416, 416, identity_letterbox(), {416.0f, 416.0f}, config);
    require(detections.size() == 1, "NMS retains the deterministic highest valid YOLOX candidate");
    require_near(detections.front().confidence, 0.72f, 0.001f, "NMS keeps the highest finite YOLOX confidence");
    require_finite_detections(detections, "YOLOX emits only finite detections");
}

void rejects_inexact_or_excessive_buffers_and_honors_cancellation() {
    const YoloXPostprocessConfig config = test_config();
    const std::vector<float> output = row(0.90f, 0.80f, 0.20f, 0.10f);
    require(postprocess_yolox_person_detections(output.data(), 1, 8, output.size() - 1, 416, 416, identity_letterbox(),
                                                {416.0f, 416.0f}, config)
                .empty(),
            "short YOLOX buffer rejected without partial output");
    require(postprocess_yolox_person_detections(output.data(), 1, 8, output.size() + 1, 416, 416, identity_letterbox(),
                                                {416.0f, 416.0f}, config)
                .empty(),
            "long YOLOX buffer rejected without partial output");
    require(postprocess_yolox_person_detections(output.data(), OnnxTensorContractLimits::max_output_rows + 1, 8,
                                                (OnnxTensorContractLimits::max_output_rows + 1) * 8, 416, 416,
                                                identity_letterbox(), {416.0f, 416.0f}, config)
                .empty(),
            "excessive YOLOX rows rejected before access or reserve");

    WorkerCancellationCoordinator cancellation;
    cancellation.request_stop();
    require(postprocess_yolox_person_detections(output.data(), 1, 8, output.size(), 416, 416, identity_letterbox(),
                                                {416.0f, 416.0f}, config, &cancellation)
                .empty(),
            "YOLOX postprocess honors terminal cancellation");
}

} // namespace

int main() {
    try {
        person_best_class_is_accepted();
        non_person_best_class_rejects_weak_person_score();
        person_near_best_class_only_within_margin();
        non_finite_rows_are_rejected();
        malformed_rows_do_not_influence_layout_or_nms();
        rejects_inexact_or_excessive_buffers_and_honors_cancellation();
    } catch (const std::exception& error) {
        std::cerr << "yolox_postprocess_tests failed: " << error.what() << '\n';
        return 1;
    }

    std::cout << "yolox_postprocess_tests passed\n";
    return 0;
}
