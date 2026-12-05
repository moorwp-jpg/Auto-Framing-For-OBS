#pragma once

#include "detector.hpp"
#include "letterbox.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace autoframing {

enum class YoloOutputParserMode {
    EndToEndXyxyConfidenceClass,
    Unsupported,
};

struct YoloPostprocessConfig {
    float score_floor = 0.30f;
    float nms_threshold = 0.45f;
    bool apply_nms = false;
};

struct YoloPostprocessResult {
    std::vector<Detection> detections;
    YoloOutputParserMode parser_mode = YoloOutputParserMode::Unsupported;
    size_t raw_detection_count = 0;
    size_t person_detection_count = 0;
    bool supported = false;
    std::string error;
};

const char* yolo_output_parser_mode_display(YoloOutputParserMode mode);

std::string format_yolo_output_shape(const std::vector<int64_t>& shape);

YoloPostprocessResult postprocess_yolo_person_detections(const float* output, const std::vector<int64_t>& shape,
                                                         size_t output_element_count, int input_width, int input_height,
                                                         const LetterboxInfo& letterbox, const Size& source_size,
                                                         const YoloPostprocessConfig& config,
                                                         const WorkerCancellationCoordinator* cancellation = nullptr);

} // namespace autoframing
