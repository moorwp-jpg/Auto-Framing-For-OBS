#pragma once

#include "detector.hpp"
#include "onnx_person_detector.hpp"
#include "pose.hpp"

#include <memory>
#include <string>

namespace autoframing {
struct OnnxPoseEstimatorConfig {
    std::string model_path;
    OnnxExecutionProvider execution_provider = OnnxExecutionProvider::Cpu;
    int device_id = 0;
    float score_floor = .25f;
    float keypoint_threshold = .30f;
};

class PoseEstimator {
  public:
    virtual ~PoseEstimator() = default;
    virtual bool ready() const = 0;
    virtual const std::string& error() const = 0;
    virtual const std::string& backend() const = 0;
    virtual PoseResult infer(const Frame& roi_frame, const Rect& source_roi, const Size& source_size,
                             uint64_t timestamp_ns, WorkerCancellationCoordinator* cancellation = nullptr) = 0;
};

class OnnxPoseEstimator final : public PoseEstimator {
  public:
    explicit OnnxPoseEstimator(OnnxPoseEstimatorConfig config);
    ~OnnxPoseEstimator() override;
    bool ready() const override;
    const std::string& error() const override;
    const std::string& backend() const override;
    PoseResult infer(const Frame& roi_frame, const Rect& source_roi, const Size& source_size, uint64_t timestamp_ns,
                     WorkerCancellationCoordinator* cancellation = nullptr) override;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace autoframing
