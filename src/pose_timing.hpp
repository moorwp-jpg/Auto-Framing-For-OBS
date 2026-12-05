#pragma once

#include "pose_scheduling.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <string>

namespace autoframing {

struct PoseTimingSnapshot {
    uint64_t last_submit_ns = 0;
    double smoothed_inference_ms = 0.0;
};

// This small state is intentionally independent of detector, tracker, and OBS locks.
// Callers take a snapshot before work and record only after inference completes.
class PoseTimingState {
  public:
    PoseTimingSnapshot snapshot() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return state_;
    }

    PoseTimingSnapshot record_inference(uint64_t submit_ns, double inference_ms) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (std::isfinite(inference_ms) && inference_ms >= 0.0) {
            state_.last_submit_ns = submit_ns;
            state_.smoothed_inference_ms = state_.smoothed_inference_ms <= 0.0
                                               ? inference_ms
                                               : state_.smoothed_inference_ms * .80 + inference_ms * .20;
        }
        return state_;
    }

    void reset() {
        std::lock_guard<std::mutex> lock(mutex_);
        state_ = {};
    }

  private:
    mutable std::mutex mutex_;
    PoseTimingSnapshot state_;
};

inline uint32_t effective_pose_interval_ms(const PoseTimingSnapshot& timing, uint32_t configured_ms) {
    return effective_pose_interval_ms(configured_ms, timing.smoothed_inference_ms);
}

// A worker-owned lifecycle may retain a failed signature so an unchanged missing/invalid model does not trigger
// construction again until settings or provider changes. Callers provide any synchronization they require.
class PoseEstimatorLifecycle {
  public:
    bool begin_signature(const std::string& signature) {
        if (signature_ == signature)
            return false;
        signature_ = signature;
        return true;
    }
    void reset() { signature_.clear(); }

  private:
    std::string signature_;
};

} // namespace autoframing
