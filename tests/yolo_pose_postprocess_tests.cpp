#include "yolo_pose_postprocess.hpp"

#include "onnx_tensor_contract.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace autoframing;
namespace {
void require(bool value, const std::string& message) {
    if (!value)
        throw std::runtime_error(message);
}
LetterboxInfo identity() {
    LetterboxInfo info;
    info.input_width = 640;
    info.input_height = 640;
    info.resized_width = 640;
    info.resized_height = 640;
    return info;
}
std::vector<float> row(float confidence = .9f) {
    std::vector<float> values(57, .0f);
    values[0] = 100;
    values[1] = 110;
    values[2] = 300;
    values[3] = 510;
    values[4] = confidence;
    values[5] = 0;
    for (size_t i = 0; i < pose_keypoint_count; ++i) {
        values[6 + i * 3] = 130.0f + float(i);
        values[7 + i * 3] = 150.0f + float(i);
        values[8 + i * 3] = .8f;
    }
    return values;
}
void parses_supported_shape_and_keypoints() {
    auto values = row();
    auto parsed = postprocess_yolo_pose(values.data(), values.size(), {1, 1, 57}, identity(), {50, 20, 640, 640},
                                        {1280, 720}, 42, {});
    require(parsed.result.supported, "supported pose shape parses");
    require(parsed.result.people.size() == 1, "one person pose");
    require(parsed.result.people[0].keypoints[0].x == 180, "ROI maps keypoint x to source");
    require(parsed.result.people[0].keypoints[0].y == 170, "ROI maps keypoint y to source");
    require(parsed.result.people[0].valid_keypoint_count == 17, "all confident keypoints valid");
}
void rejects_bad_shape_and_non_finite_values() {
    auto values = row();
    auto bad = postprocess_yolo_pose(values.data(), values.size(), {1, 57, 1}, identity(), {0, 0, 640, 640}, {640, 640},
                                     0, {});
    require(!bad.result.supported && bad.result.error.find("unsupported_layout") != std::string::npos,
            "bad shape reports clear error");
    values[9] = std::numeric_limits<float>::quiet_NaN();
    auto nan = postprocess_yolo_pose(values.data(), values.size(), {1, 1, 57}, identity(), {0, 0, 640, 640}, {640, 640},
                                     0, {});
    require(nan.result.people.empty(), "NaN row rejected");

    values = row();
    values[9] = std::numeric_limits<float>::infinity();
    const auto positive_infinity = postprocess_yolo_pose(values.data(), values.size(), {1, 1, 57}, identity(),
                                                         {0.0f, 0.0f, 640.0f, 640.0f}, {640.0f, 640.0f}, 0, {});
    require(positive_infinity.result.people.empty(), "positive infinity row rejected");

    values = row();
    values[9] = -std::numeric_limits<float>::infinity();
    const auto negative_infinity = postprocess_yolo_pose(values.data(), values.size(), {1, 1, 57}, identity(),
                                                         {0.0f, 0.0f, 640.0f, 640.0f}, {640.0f, 640.0f}, 0, {});
    require(negative_infinity.result.people.empty(), "negative infinity row rejected");
}
void rejects_inexact_or_excessive_buffers_and_honors_cancellation() {
    auto values = row();
    const auto short_buffer = postprocess_yolo_pose(values.data(), values.size() - 1, {1, 1, 57}, identity(),
                                                    {0, 0, 640, 640}, {640, 640}, 0, {});
    require(!short_buffer.result.supported && short_buffer.result.people.empty(),
            "short pose buffer rejected without partial output");
    const auto long_buffer = postprocess_yolo_pose(values.data(), values.size() + 1, {1, 1, 57}, identity(),
                                                   {0, 0, 640, 640}, {640, 640}, 0, {});
    require(!long_buffer.result.supported && long_buffer.result.people.empty(),
            "long pose buffer rejected without partial output");
    const auto excessive = postprocess_yolo_pose(values.data(), (OnnxTensorContractLimits::max_output_rows + 1) * 57,
                                                 {1, 10001, 57}, identity(), {0, 0, 640, 640}, {640, 640}, 0, {});
    require(!excessive.result.supported && excessive.result.people.empty(),
            "excessive pose rows rejected before access or reserve");

    WorkerCancellationCoordinator cancellation;
    cancellation.request_stop();
    const auto cancelled = postprocess_yolo_pose(values.data(), values.size(), {1, 1, 57}, identity(), {0, 0, 640, 640},
                                                 {640, 640}, 0, {}, &cancellation);
    require(cancelled.result.supported && cancelled.result.people.empty(),
            "pose postprocess honors terminal cancellation");
}
void maps_letterbox_and_multiple_instances() {
    auto first = row();
    first[1] = 160;
    first[3] = 360;
    auto second = row(.8f);
    second[0] = 300;
    second[1] = 160;
    second[2] = 500;
    second[3] = 360;
    first.insert(first.end(), second.begin(), second.end());
    LetterboxInfo box = identity();
    box.scale = .5f;
    box.resized_height = 360;
    box.pad_y = 140;
    auto parsed =
        postprocess_yolo_pose(first.data(), first.size(), {1, 2, 57}, box, {0, 0, 1280, 720}, {1280, 720}, 0, {});
    require(parsed.result.people.size() == 2, "multiple instances retained");
    require(std::fabs(parsed.result.people[0].source_space_person_box.y - 40) < .01f, "letterbox padding removed");
}
} // namespace
int main() {
    try {
        parses_supported_shape_and_keypoints();
        rejects_bad_shape_and_non_finite_values();
        maps_letterbox_and_multiple_instances();
        rejects_inexact_or_excessive_buffers_and_honors_cancellation();
    } catch (const std::exception& e) {
        std::cerr << "yolo_pose_postprocess_tests failed: " << e.what() << '\n';
        return 1;
    }
    std::cout << "yolo_pose_postprocess_tests passed\n";
}
