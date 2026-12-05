#pragma once

#include "letterbox.hpp"
#include "pose.hpp"
#include "worker_cancellation.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace autoframing {

// Tested yolo26n-pose export shape: [1, N, 57], where each row is xyxy,
// confidence, class id, then 17 (x, y, confidence) keypoints. Other layouts
// are rejected rather than guessed.
struct YoloPosePostprocessConfig {
    float score_floor = .25f;
    float keypoint_threshold = .30f;
};
struct YoloPosePostprocessResult {
    PoseResult result;
    size_t raw_instance_count = 0;
    std::string parser_description;
};

std::string format_yolo_pose_output_shape(const std::vector<int64_t>& shape);
YoloPosePostprocessResult postprocess_yolo_pose(const float* output, size_t output_count,
                                                const std::vector<int64_t>& shape, const LetterboxInfo& letterbox,
                                                const Rect& source_roi, const Size& source_size, uint64_t timestamp_ns,
                                                const YoloPosePostprocessConfig& config,
                                                const WorkerCancellationCoordinator* cancellation = nullptr);
} // namespace autoframing
