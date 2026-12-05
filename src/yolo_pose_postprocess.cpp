#include "yolo_pose_postprocess.hpp"

#include "onnx_tensor_contract.hpp"

#include <cmath>

namespace autoframing {
namespace {
constexpr size_t pose_row_width = 6 + pose_keypoint_count * 3;
bool finite(float value) { return std::isfinite(value); }
bool cancelled(const WorkerCancellationCoordinator* cancellation) noexcept {
    return cancellation != nullptr && cancellation->stop_requested();
}
float source_x(float model_x, const LetterboxInfo& box, const Rect& roi) {
    return (model_x - box.pad_x) / box.scale + roi.x;
}
float source_y(float model_y, const LetterboxInfo& box, const Rect& roi) {
    return (model_y - box.pad_y) / box.scale + roi.y;
}
} // namespace

std::string format_yolo_pose_output_shape(const std::vector<int64_t>& shape) {
    std::string value = "[";
    for (size_t i = 0; i < shape.size(); ++i) {
        if (i)
            value += ", ";
        value += std::to_string(shape[i]);
    }
    return value + "]";
}

YoloPosePostprocessResult postprocess_yolo_pose(const float* output, size_t output_count,
                                                const std::vector<int64_t>& shape, const LetterboxInfo& letterbox,
                                                const Rect& source_roi, const Size& source_size, uint64_t timestamp_ns,
                                                const YoloPosePostprocessConfig& config,
                                                const WorkerCancellationCoordinator* cancellation) {
    YoloPosePostprocessResult parsed;
    parsed.parser_description = "[1, N, 57] xyxy confidence class + 17 x/y/confidence keypoints";
    if (!output || !source_size.valid() || !source_roi.valid() || letterbox.scale <= 0.0f) {
        parsed.result.error = "Pose postprocess received invalid buffers, ROI, or transforms.";
        return parsed;
    }
    const TensorContractResult contract = validate_output_tensor_contract(
        OnnxModelContractKind::YoloPose, {TensorValueKind::Tensor, TensorElementType::Float32, shape}, output_count);
    if (!contract.accepted) {
        parsed.result.error = tensor_contract_error_message(contract);
        return parsed;
    }
    const size_t rows = contract.rows;
    parsed.result.supported = true;
    parsed.result.timestamp_ns = timestamp_ns;
    parsed.raw_instance_count = rows;
    for (size_t row_index = 0; row_index < rows; ++row_index) {
        if (cancelled(cancellation)) {
            parsed.result.people.clear();
            return parsed;
        }
        const float* row = output + row_index * pose_row_width;
        bool row_finite = true;
        for (size_t column = 0; column < pose_row_width; ++column)
            row_finite = row_finite && finite(row[column]);
        if (!row_finite || row[4] < config.score_floor)
            continue;
        Rect model_box{std::min(row[0], row[2]), std::min(row[1], row[3]), std::fabs(row[2] - row[0]),
                       std::fabs(row[3] - row[1])};
        Rect roi_box = map_letterboxed_model_box_to_source(model_box, letterbox, {source_roi.width, source_roi.height});
        if (!roi_box.valid())
            continue;
        PersonPose pose;
        pose.person_confidence = row[4];
        pose.timestamp_ns = timestamp_ns;
        pose.source_space_person_box = clamp_rect_to_size(
            {roi_box.x + source_roi.x, roi_box.y + source_roi.y, roi_box.width, roi_box.height}, source_size);
        for (size_t key_index = 0; key_index < pose_keypoint_count; ++key_index) {
            const size_t offset = 6 + key_index * 3;
            PoseKeypoint& key = pose.keypoints[key_index];
            key.x = std::clamp(source_x(row[offset], letterbox, source_roi), 0.0f, source_size.width);
            key.y = std::clamp(source_y(row[offset + 1], letterbox, source_roi), 0.0f, source_size.height);
            key.confidence = row[offset + 2];
            key.valid = key.confidence >= config.keypoint_threshold;
            if (key.valid) {
                ++pose.valid_keypoint_count;
                if (key_index <= static_cast<size_t>(PoseKeypointId::RightEar))
                    ++pose.face_keypoint_count;
                if (key_index == static_cast<size_t>(PoseKeypointId::LeftShoulder) ||
                    key_index == static_cast<size_t>(PoseKeypointId::RightShoulder))
                    ++pose.shoulder_keypoint_count;
            }
        }
        parsed.result.people.push_back(pose);
    }
    return parsed;
}
} // namespace autoframing
