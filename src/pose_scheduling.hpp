#pragma once

#include <algorithm>
#include <cstdint>

namespace autoframing {
inline uint32_t effective_pose_interval_ms(uint32_t configured_ms, double smoothed_inference_ms,
                                           double safety_multiplier = 1.30) {
    return std::max(configured_ms, static_cast<uint32_t>(std::max(0.0, smoothed_inference_ms * safety_multiplier)));
}
enum class PoseSkipReason {
    None,
    Disabled,
    GroupMode,
    NoPresenter,
    ModelUnavailable,
    DetectorFramePending,
    ReacquisitionActive,
    DetectorStale,
    PoseStillFresh,
    IntervalNotElapsed,
    InvalidRoi,
    PoseAssociationFailed,
    AnchorConsistencyRejected,
    StaleGeneration
};
inline const char* pose_skip_reason_name(PoseSkipReason reason) {
    switch (reason) {
    case PoseSkipReason::None:
        return "";
    case PoseSkipReason::Disabled:
        return "pose disabled";
    case PoseSkipReason::GroupMode:
        return "group mode";
    case PoseSkipReason::NoPresenter:
        return "no presenter";
    case PoseSkipReason::ModelUnavailable:
        return "pose model unavailable";
    case PoseSkipReason::DetectorFramePending:
        return "detector frame pending";
    case PoseSkipReason::ReacquisitionActive:
        return "reacquisition active";
    case PoseSkipReason::DetectorStale:
        return "detector result stale";
    case PoseSkipReason::PoseStillFresh:
        return "pose result still fresh";
    case PoseSkipReason::IntervalNotElapsed:
        return "pose interval not elapsed";
    case PoseSkipReason::InvalidRoi:
        return "invalid pose ROI";
    case PoseSkipReason::PoseAssociationFailed:
        return "pose association failed";
    case PoseSkipReason::AnchorConsistencyRejected:
        return "anchor consistency rejection";
    case PoseSkipReason::StaleGeneration:
        return "stale pipeline generation";
    }
    return "pose skipped";
}
struct PoseSchedulingState {
    bool enabled = false, presenter_mode = false, presenter_available = false, model_ready = false,
         detector_busy = false, adaptive_reacquisition = false, pending = false, detector_stale = false,
         recent_pose_fresh = false;
    uint64_t now_ns = 0, last_submit_ns = 0;
    uint32_t effective_interval_ms = 300;
};
inline PoseSkipReason pose_skip_reason(const PoseSchedulingState& state) {
    if (!state.enabled)
        return PoseSkipReason::Disabled;
    if (!state.presenter_mode)
        return PoseSkipReason::GroupMode;
    if (!state.presenter_available)
        return PoseSkipReason::NoPresenter;
    if (!state.model_ready)
        return PoseSkipReason::ModelUnavailable;
    if (state.detector_busy || state.pending)
        return PoseSkipReason::DetectorFramePending;
    if (state.adaptive_reacquisition)
        return PoseSkipReason::ReacquisitionActive;
    if (state.detector_stale)
        return PoseSkipReason::DetectorStale;
    if (state.recent_pose_fresh)
        return PoseSkipReason::PoseStillFresh;
    if (state.last_submit_ns != 0 && state.now_ns >= state.last_submit_ns &&
        state.now_ns - state.last_submit_ns < static_cast<uint64_t>(state.effective_interval_ms) * 1000000ULL)
        return PoseSkipReason::IntervalNotElapsed;
    return PoseSkipReason::None;
}
inline bool should_schedule_pose(const PoseSchedulingState& state) {
    return pose_skip_reason(state) == PoseSkipReason::None;
}

struct DetectionPoseDelivery {
    double detector_inference_ms = 0.0;
    bool detector_published = false;
    bool pose_started = false;
    void mark_detector_complete(double elapsed_ms) { detector_inference_ms = elapsed_ms; }
    void mark_detector_published() { detector_published = true; }
    bool begin_pose() {
        if (!detector_published)
            return false;
        pose_started = true;
        return true;
    }
};
} // namespace autoframing
