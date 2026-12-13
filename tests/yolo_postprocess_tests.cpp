#include "yolo_postprocess.hpp"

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

LetterboxInfo identity_letterbox() {
    LetterboxInfo letterbox;
    letterbox.input_width = 640;
    letterbox.input_height = 640;
    letterbox.resized_width = 640;
    letterbox.resized_height = 640;
    letterbox.scale = 1.0f;
    letterbox.pad_x = 0.0f;
    letterbox.pad_y = 0.0f;
    return letterbox;
}

YoloPostprocessConfig test_config() {
    YoloPostprocessConfig config;
    config.score_floor = 0.30f;
    config.nms_threshold = 0.45f;
    config.apply_nms = false;
    return config;
}

YoloPostprocessResult postprocess(const std::vector<float>& output, const std::vector<int64_t>& shape,
                                  YoloPostprocessConfig config = test_config()) {
    return postprocess_yolo_person_detections(output.data(), shape, output.size(), 640, 640, identity_letterbox(),
                                              {640.0f, 640.0f}, config);
}

void require_finite_detections(const std::vector<Detection>& detections, const std::string& message) {
    for (const Detection& detection : detections) {
        require(valid_detection(detection), message);
    }
}

void end_to_end_person_output_is_parsed() {
    const std::vector<float> output = {
        100.0f, 110.0f, 220.0f, 330.0f, 0.82f, 0.0f,
    };

    const YoloPostprocessResult result = postprocess(output, {1, 1, 6});

    require(result.supported, "end-to-end shape is supported");
    require(result.parser_mode == YoloOutputParserMode::EndToEndXyxyConfidenceClass, "parser mode is end-to-end");
    require(result.raw_detection_count == 1, "raw detection count is tracked");
    require(result.person_detection_count == 1, "person detection count is tracked");
    require(result.detections.size() == 1, "one person detection survives");
    require_near(result.detections.front().box.x, 100.0f, 0.001f, "x1 maps to box x");
    require_near(result.detections.front().box.y, 110.0f, 0.001f, "y1 maps to box y");
    require_near(result.detections.front().box.width, 120.0f, 0.001f, "xyxy maps to width");
    require_near(result.detections.front().box.height, 220.0f, 0.001f, "xyxy maps to height");
    require_near(result.detections.front().confidence, 0.82f, 0.001f, "confidence is preserved");
    require(result.detections.front().class_id == 0, "class id is person");
}

void non_person_classes_are_filtered() {
    const std::vector<float> output = {
        100.0f, 110.0f, 220.0f, 330.0f, 0.92f, 1.0f, 250.0f, 260.0f, 420.0f, 520.0f, 0.72f, 0.0f,
    };

    const YoloPostprocessResult result = postprocess(output, {1, 2, 6});

    require(result.supported, "shape remains supported");
    require(result.person_detection_count == 1, "only person class is counted");
    require(result.detections.size() == 1, "only person class is emitted");
    require_near(result.detections.front().confidence, 0.72f, 0.001f, "person confidence is preserved");
}

void confidence_threshold_filters_weak_detections() {
    const std::vector<float> output = {
        100.0f, 110.0f, 220.0f, 330.0f, 0.29f, 0.0f, 250.0f, 260.0f, 420.0f, 520.0f, 0.31f, 0.0f,
    };

    const YoloPostprocessResult result = postprocess(output, {1, 2, 6});

    require(result.person_detection_count == 1, "only detection above score floor remains");
    require(result.detections.size() == 1, "one detection is emitted above score floor");
    require_near(result.detections.front().confidence, 0.31f, 0.001f, "threshold keeps the stronger detection");
}

void letterbox_mapping_uses_source_coordinates() {
    LetterboxInfo letterbox;
    letterbox.input_width = 640;
    letterbox.input_height = 640;
    letterbox.resized_width = 640;
    letterbox.resized_height = 360;
    letterbox.scale = 0.5f;
    letterbox.pad_x = 0.0f;
    letterbox.pad_y = 140.0f;

    const std::vector<float> output = {
        50.0f, 160.0f, 150.0f, 260.0f, 0.80f, 0.0f,
    };
    const YoloPostprocessResult result = postprocess_yolo_person_detections(
        output.data(), {1, 1, 6}, output.size(), 640, 640, letterbox, {1280.0f, 720.0f}, test_config());

    require(result.detections.size() == 1, "letterboxed detection survives");
    require_near(result.detections.front().box.x, 100.0f, 0.001f, "letterbox x maps to source");
    require_near(result.detections.front().box.y, 40.0f, 0.001f, "letterbox y subtracts pad then scales");
    require_near(result.detections.front().box.width, 200.0f, 0.001f, "letterbox width scales");
    require_near(result.detections.front().box.height, 200.0f, 0.001f, "letterbox height scales");
}

void optional_nms_suppresses_overlapping_boxes() {
    std::vector<float> output = {
        100.0f, 100.0f, 220.0f, 260.0f, 0.90f, 0.0f, 108.0f, 112.0f, 228.0f, 268.0f, 0.80f, 0.0f,
    };
    YoloPostprocessConfig config = test_config();
    config.apply_nms = true;

    const YoloPostprocessResult result = postprocess(output, {1, 2, 6}, config);

    require(result.person_detection_count == 2, "both candidates are counted before optional NMS");
    require(result.detections.size() == 1, "overlapping boxes are suppressed when optional NMS is enabled");
    require_near(result.detections.front().confidence, 0.90f, 0.001f, "NMS keeps the highest confidence box");
}

void candidate_floor_preserves_very_low_person_candidate_for_bytetrack() {
    const std::vector<float> output = {
        100.0f, 100.0f, 220.0f, 260.0f, 0.06f, 0.0f,
    };
    YoloPostprocessConfig config = test_config();
    config.score_floor = 0.04f;
    const YoloPostprocessResult result = postprocess(output, {1, 1, 6}, config);
    require(result.detections.size() == 1, "0.06 YOLO person candidate survives the ByteTrack candidate floor");
    require_near(result.detections.front().confidence, 0.06f, 0.001f,
                 "postprocessor preserves low candidate confidence for tracker decisions");
}

void unsupported_raw_shape_returns_clear_error() {
    const std::vector<float> output(84 * 10, 0.0f);
    const YoloPostprocessResult result = postprocess(output, {1, 84, 10});

    require(!result.supported, "raw YOLO shape is not supported yet");
    require(result.error.find("Unsupported YOLO output shape [1, 84, 10]") != std::string::npos,
            "error names unsupported shape");
    require(result.error.find("Raw YOLO outputs require decoder/NMS support") != std::string::npos,
            "error explains raw output limitation");
}

void non_finite_rows_and_unsafe_classes_are_rejected() {
    const std::vector<float> non_finite_values = {
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
    };
    for (size_t component = 0; component < 6; ++component) {
        for (const float value : non_finite_values) {
            std::vector<float> output = {100.0f, 110.0f, 220.0f, 330.0f, 0.82f, 0.0f};
            output[component] = value;
            const YoloPostprocessResult result = postprocess(output, {1, 1, 6});
            require(result.detections.empty(), "non-finite end-to-end YOLO value is rejected");
        }
    }

    for (const float unsafe_class :
         {std::numeric_limits<float>::max(), static_cast<float>(std::numeric_limits<int>::max())}) {
        const std::vector<float> output = {100.0f, 110.0f, 220.0f, 330.0f, 0.82f, unsafe_class};
        require(postprocess(output, {1, 1, 6}).detections.empty(),
                "out-of-range end-to-end YOLO class is rejected before integer conversion");
    }
}

void mixed_rows_preserve_valid_detections_with_and_without_nms() {
    const std::vector<float> output = {
        100.0f, 100.0f, 220.0f, 260.0f, 0.90f, 0.0f,   std::numeric_limits<float>::quiet_NaN(),
        100.0f, 220.0f, 260.0f, 0.99f,  0.0f,  108.0f, 112.0f,
        228.0f, 268.0f, 0.80f,  0.0f,
    };
    YoloPostprocessConfig no_nms = test_config();
    const YoloPostprocessResult without_nms = postprocess(output, {1, 3, 6}, no_nms);
    require(without_nms.person_detection_count == 2 && without_nms.detections.size() == 2,
            "malformed YOLO row does not discard valid rows without NMS");
    require_finite_detections(without_nms.detections, "YOLO emits only finite detections without NMS");

    no_nms.apply_nms = true;
    const YoloPostprocessResult with_nms = postprocess(output, {1, 3, 6}, no_nms);
    require(with_nms.person_detection_count == 2 && with_nms.detections.size() == 1,
            "malformed YOLO row does not affect NMS candidates");
    require_near(with_nms.detections.front().confidence, 0.90f, 0.001f, "NMS keeps the highest finite YOLO score");
    require_finite_detections(with_nms.detections, "YOLO emits only finite detections with NMS");
}

void rejects_inexact_or_excessive_buffers_and_honors_cancellation() {
    const std::vector<float> output = {100.0f, 110.0f, 220.0f, 330.0f, 0.82f, 0.0f};
    const auto short_buffer = postprocess_yolo_person_detections(output.data(), {1, 1, 6}, output.size() - 1, 640, 640,
                                                                 identity_letterbox(), {640.0f, 640.0f}, test_config());
    require(!short_buffer.supported && short_buffer.detections.empty(),
            "short YOLO buffer rejected without partial output");
    const auto long_buffer = postprocess_yolo_person_detections(output.data(), {1, 1, 6}, output.size() + 1, 640, 640,
                                                                identity_letterbox(), {640.0f, 640.0f}, test_config());
    require(!long_buffer.supported && long_buffer.detections.empty(),
            "long YOLO buffer rejected without partial output");
    const auto excessive = postprocess_yolo_person_detections(output.data(), {1, 10001, 6}, 10001 * 6, 640, 640,
                                                              identity_letterbox(), {640.0f, 640.0f}, test_config());
    require(!excessive.supported && excessive.detections.empty(),
            "excessive YOLO rows rejected before access or reserve");

    WorkerCancellationCoordinator cancellation;
    cancellation.request_stop();
    const auto cancelled =
        postprocess_yolo_person_detections(output.data(), {1, 1, 6}, output.size(), 640, 640, identity_letterbox(),
                                           {640.0f, 640.0f}, test_config(), &cancellation);
    require(cancelled.supported && cancelled.detections.empty(), "YOLO postprocess honors terminal cancellation");
}

} // namespace

int main() {
    try {
        end_to_end_person_output_is_parsed();
        non_person_classes_are_filtered();
        confidence_threshold_filters_weak_detections();
        letterbox_mapping_uses_source_coordinates();
        optional_nms_suppresses_overlapping_boxes();
        candidate_floor_preserves_very_low_person_candidate_for_bytetrack();
        unsupported_raw_shape_returns_clear_error();
        non_finite_rows_and_unsafe_classes_are_rejected();
        mixed_rows_preserve_valid_detections_with_and_without_nms();
        rejects_inexact_or_excessive_buffers_and_honors_cancellation();
    } catch (const std::exception& error) {
        std::cerr << "yolo_postprocess_tests failed: " << error.what() << '\n';
        return 1;
    }

    std::cout << "yolo_postprocess_tests passed\n";
    return 0;
}
