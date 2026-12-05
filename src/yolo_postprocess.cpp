#include "yolo_postprocess.hpp"

#include "onnx_tensor_contract.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

namespace autoframing {
namespace {

constexpr int person_class_id = 0;

struct Candidate {
    Rect box;
    float score = 0.0f;
};

bool row_is_finite(const float* row) {
    if (row == nullptr) {
        return false;
    }
    for (size_t column = 0; column < 6; ++column) {
        if (!std::isfinite(row[column])) {
            return false;
        }
    }
    return true;
}

bool valid_candidate(const Candidate& candidate) {
    return candidate.box.finite() && candidate.box.valid() && std::isfinite(candidate.score);
}

bool valid_positive_dim(int64_t value) { return value > 0; }

bool is_known_raw_yolo_shape(const std::vector<int64_t>& shape) {
    if (shape.size() != 3 || shape[0] != 1) {
        return false;
    }

    const int64_t a = shape[1];
    const int64_t b = shape[2];
    return ((a == 84 || a == 85) && valid_positive_dim(b)) || (valid_positive_dim(a) && (b == 84 || b == 85));
}

bool cancelled(const WorkerCancellationCoordinator* cancellation) noexcept {
    return cancellation != nullptr && cancellation->stop_requested();
}

std::vector<Detection> nms(std::vector<Candidate> candidates, float nms_threshold,
                           const WorkerCancellationCoordinator* cancellation) {
    candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
                                    [](const Candidate& candidate) { return !valid_candidate(candidate); }),
                     candidates.end());
    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& a, const Candidate& b) { return a.score > b.score; });

    std::vector<Detection> detections;
    std::vector<bool> suppressed(candidates.size(), false);

    for (size_t i = 0; i < candidates.size(); ++i) {
        if (cancelled(cancellation))
            return {};
        if (suppressed[i]) {
            continue;
        }

        Detection detection;
        detection.box = candidates[i].box;
        detection.confidence = candidates[i].score;
        detection.class_id = person_class_id;
        detections.push_back(detection);

        for (size_t j = i + 1; j < candidates.size(); ++j) {
            if ((j & 63U) == 0U && cancelled(cancellation))
                return {};
            if (!suppressed[j] && intersection_over_union(candidates[i].box, candidates[j].box) > nms_threshold) {
                suppressed[j] = true;
            }
        }
    }

    return detections;
}

Rect xyxy_to_rect(float x1, float y1, float x2, float y2) {
    const float left = std::min(x1, x2);
    const float top = std::min(y1, y2);
    const float right = std::max(x1, x2);
    const float bottom = std::max(y1, y2);
    return {left, top, right - left, bottom - top};
}

Rect scale_normalized_box_if_needed(Rect box, int input_width, int input_height) {
    if (box.right() <= 1.5f && box.bottom() <= 1.5f && box.left() >= -0.5f && box.top() >= -0.5f) {
        box.x *= static_cast<float>(input_width);
        box.width *= static_cast<float>(input_width);
        box.y *= static_cast<float>(input_height);
        box.height *= static_cast<float>(input_height);
    }
    return box;
}

YoloPostprocessResult unsupported_result(const std::vector<int64_t>& shape) {
    YoloPostprocessResult result;
    const std::string formatted_shape = format_yolo_output_shape(shape);
    result.error = "Unsupported YOLO output shape " + formatted_shape + ". ";
    if (is_known_raw_yolo_shape(shape)) {
        // TODO: Add raw YOLO decoder support for [1, N, 84], [1, 84, N], [1, N, 85], and [1, 85, N].
        result.error += "Raw YOLO outputs require decoder/NMS support that is not implemented yet. Export YOLO26 with "
                        "end-to-end output first.";
    } else {
        result.error += "Expected end-to-end detections shaped [1, N, 6] with x1, y1, x2, y2, confidence, class_id.";
    }
    return result;
}

} // namespace

const char* yolo_output_parser_mode_display(YoloOutputParserMode mode) {
    switch (mode) {
    case YoloOutputParserMode::EndToEndXyxyConfidenceClass:
        return "end-to-end xyxy confidence class";
    case YoloOutputParserMode::Unsupported:
    default:
        return "unsupported";
    }
}

std::string format_yolo_output_shape(const std::vector<int64_t>& shape) {
    std::string formatted = "[";
    for (size_t i = 0; i < shape.size(); ++i) {
        if (i > 0) {
            formatted += ", ";
        }
        formatted += std::to_string(shape[i]);
    }
    formatted += "]";
    return formatted;
}

YoloPostprocessResult postprocess_yolo_person_detections(const float* output, const std::vector<int64_t>& shape,
                                                         size_t output_element_count, int input_width, int input_height,
                                                         const LetterboxInfo& letterbox, const Size& source_size,
                                                         const YoloPostprocessConfig& config,
                                                         const WorkerCancellationCoordinator* cancellation) {
    if (output == nullptr || input_width <= 0 || input_height <= 0 || !source_size.valid()) {
        YoloPostprocessResult result;
        result.error = "YOLO postprocess received invalid input buffers or dimensions.";
        return result;
    }

    const TensorContractResult contract = validate_output_tensor_contract(
        OnnxModelContractKind::YoloEndToEndPerson, {TensorValueKind::Tensor, TensorElementType::Float32, shape},
        output_element_count);
    if (!contract.accepted) {
        if (contract.reason != TensorContractReason::UnsupportedLayout)
            return {{}, YoloOutputParserMode::Unsupported, 0, 0, false, tensor_contract_error_message(contract)};
        return unsupported_result(shape);
    }

    YoloPostprocessResult result;
    result.supported = true;
    result.parser_mode = YoloOutputParserMode::EndToEndXyxyConfidenceClass;
    result.raw_detection_count = contract.rows;

    std::vector<Candidate> candidates;
    candidates.reserve(result.raw_detection_count);

    for (size_t i = 0; i < result.raw_detection_count; ++i) {
        if ((i & 63U) == 0U && cancelled(cancellation))
            return result;
        const float* row = output + i * 6;
        if (!row_is_finite(row)) {
            continue;
        }
        const float confidence = row[4];
        const double rounded_class = std::round(static_cast<double>(row[5]));
        if (rounded_class < static_cast<double>(std::numeric_limits<int>::lowest()) ||
            rounded_class > static_cast<double>(std::numeric_limits<int>::max())) {
            continue;
        }
        const int class_id = static_cast<int>(rounded_class);
        if (class_id != person_class_id || confidence < config.score_floor || !std::isfinite(confidence)) {
            continue;
        }

        Rect box =
            scale_normalized_box_if_needed(xyxy_to_rect(row[0], row[1], row[2], row[3]), input_width, input_height);
        box = map_letterboxed_model_box_to_source(box, letterbox, source_size);
        if (box.finite() && box.valid() && std::isfinite(confidence)) {
            candidates.push_back({box, confidence});
        }
    }

    result.person_detection_count = candidates.size();
    if (config.apply_nms) {
        result.detections = nms(std::move(candidates), config.nms_threshold, cancellation);
    } else {
        result.detections.reserve(candidates.size());
        for (const Candidate& candidate : candidates) {
            if (cancelled(cancellation)) {
                result.detections.clear();
                return result;
            }
            Detection detection;
            detection.box = candidate.box;
            detection.confidence = candidate.score;
            detection.class_id = person_class_id;
            result.detections.push_back(detection);
        }
    }

    return result;
}

} // namespace autoframing
