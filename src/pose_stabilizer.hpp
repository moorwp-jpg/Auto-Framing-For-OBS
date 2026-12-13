#pragma once

#include "pose.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace autoframing {

enum class PoseFramingState { Inactive, Acquiring, Active, Holding, Fallback };

inline const char* pose_framing_state_name(PoseFramingState state) {
    switch (state) {
    case PoseFramingState::Inactive:
        return "inactive";
    case PoseFramingState::Acquiring:
        return "acquiring";
    case PoseFramingState::Active:
        return "active";
    case PoseFramingState::Holding:
        return "holding";
    case PoseFramingState::Fallback:
        return "fallback";
    }
    return "fallback";
}

struct PoseAnchorRuntime {
    PoseFramingState state = PoseFramingState::Inactive;
    PoseFramingAnchor stable_anchor;
    PoseFramingAnchor candidate_anchor;
    uint32_t candidate_valid_results = 0;
    int active_track_id = -1;
    uint64_t last_valid_pose_ns = 0;
    uint64_t hold_start_ns = 0;
    PoseAnchorMethod previous_method = PoseAnchorMethod::TrackBoxFallback;
    std::string fallback_reason;
    bool latest_result_associated = false;
};

class PoseAnchorStabilizer {
  public:
    static constexpr uint64_t kHoldDurationNs = 750000000ULL;

    void reset(const std::string& reason = "inactive") {
        runtime_ = {};
        runtime_.state = PoseFramingState::Inactive;
        runtime_.fallback_reason = reason;
    }

    void fallback_now(const std::string& reason) {
        runtime_.previous_method = runtime_.stable_anchor.method;
        runtime_.stable_anchor = {};
        runtime_.candidate_anchor = {};
        runtime_.candidate_valid_results = 0;
        runtime_.active_track_id = -1;
        runtime_.last_valid_pose_ns = 0;
        runtime_.hold_start_ns = 0;
        runtime_.latest_result_associated = false;
        runtime_.state = PoseFramingState::Fallback;
        runtime_.fallback_reason = reason;
    }

    bool observe_valid(const PoseFramingAnchor& raw, int track_id, const Rect& track_box, uint64_t now_ns) {
        runtime_.latest_result_associated = false;
        if (!raw.valid || track_id < 0 || !anchor_within_track_safety(raw, track_box)) {
            // A single malformed result is treated as a temporary loss. Track mismatches are invalidated separately.
            observe_missing(track_id, now_ns, "anchor consistency rejection");
            return false;
        }

        if (runtime_.active_track_id >= 0 && runtime_.active_track_id != track_id) {
            fallback_now("selected track changed");
        }
        runtime_.latest_result_associated = true;

        if (runtime_.state == PoseFramingState::Active || runtime_.state == PoseFramingState::Holding) {
            if (!anchors_consistent(runtime_.stable_anchor, raw, track_box)) {
                observe_missing(track_id, now_ns, "anchor consistency rejection");
                return false;
            }
            runtime_.stable_anchor = smooth(runtime_.stable_anchor, raw, now_ns);
            runtime_.active_track_id = track_id;
            runtime_.last_valid_pose_ns = now_ns;
            runtime_.hold_start_ns = 0;
            runtime_.state = PoseFramingState::Active;
            runtime_.fallback_reason.clear();
            return true;
        }

        if (runtime_.state == PoseFramingState::Acquiring && runtime_.active_track_id == track_id &&
            anchors_consistent(runtime_.candidate_anchor, raw, track_box)) {
            runtime_.candidate_anchor = smooth(runtime_.candidate_anchor, raw, now_ns);
            ++runtime_.candidate_valid_results;
        } else {
            runtime_.candidate_anchor = raw;
            runtime_.candidate_anchor.timestamp_ns = now_ns;
            runtime_.candidate_valid_results = 1;
            runtime_.active_track_id = track_id;
            runtime_.state = PoseFramingState::Acquiring;
            runtime_.fallback_reason.clear();
        }

        if (runtime_.candidate_valid_results < 2)
            return false;

        runtime_.stable_anchor = runtime_.candidate_anchor;
        runtime_.last_valid_pose_ns = now_ns;
        runtime_.hold_start_ns = 0;
        runtime_.state = PoseFramingState::Active;
        runtime_.fallback_reason.clear();
        return true;
    }

    void observe_missing(int selected_track_id, uint64_t now_ns, const std::string& reason, bool immediate = false) {
        runtime_.latest_result_associated = false;
        if (immediate || selected_track_id < 0 ||
            (runtime_.active_track_id >= 0 && runtime_.active_track_id != selected_track_id)) {
            fallback_now(reason);
            return;
        }
        if (runtime_.state == PoseFramingState::Acquiring) {
            fallback_now(reason);
            return;
        }
        if (runtime_.state != PoseFramingState::Active && runtime_.state != PoseFramingState::Holding) {
            runtime_.state = PoseFramingState::Fallback;
            runtime_.fallback_reason = reason;
            return;
        }
        if (now_ns - runtime_.last_valid_pose_ns >= kHoldDurationNs) {
            fallback_now(reason);
            return;
        }
        runtime_.state = PoseFramingState::Holding;
        if (runtime_.hold_start_ns == 0)
            runtime_.hold_start_ns = now_ns;
        runtime_.fallback_reason = reason;
        const double age =
            static_cast<double>(now_ns - runtime_.last_valid_pose_ns) / static_cast<double>(kHoldDurationNs);
        runtime_.stable_anchor.confidence *= static_cast<float>(std::max(0.15, 1.0 - std::clamp(age, 0.0, 1.0) * 0.6));
    }

    const PoseFramingAnchor* anchor_for_track(int selected_track_id, uint64_t now_ns) {
        if (selected_track_id < 0 || runtime_.active_track_id != selected_track_id) {
            fallback_now("selected track changed");
            return nullptr;
        }
        if ((runtime_.state == PoseFramingState::Active || runtime_.state == PoseFramingState::Holding) &&
            now_ns - runtime_.last_valid_pose_ns >= kHoldDurationNs) {
            fallback_now("pose result stale");
        }
        return (runtime_.state == PoseFramingState::Active || runtime_.state == PoseFramingState::Holding) &&
                       runtime_.stable_anchor.valid
                   ? &runtime_.stable_anchor
                   : nullptr;
    }

    const PoseAnchorRuntime& runtime() const { return runtime_; }

  private:
    static bool anchor_within_track_safety(const PoseFramingAnchor& anchor, const Rect& box) {
        if (!box.valid() || anchor.confidence < 0.25)
            return false;
        const float center_x = box.x + box.width * 0.5f;
        const float center_y = box.y + box.height * 0.5f;
        const float dx = std::abs(anchor.anchor_x - center_x);
        const float dy = std::abs(anchor.anchor_y - center_y);
        return dx <= box.width * 0.9f && dy <= box.height * 0.9f &&
               anchor.estimated_head_top >= box.y - box.height * 0.25f &&
               anchor.estimated_head_top <= box.y + box.height * 0.8f;
    }

    static bool anchors_consistent(const PoseFramingAnchor& previous, const PoseFramingAnchor& next, const Rect& box) {
        if (!previous.valid || !anchor_within_track_safety(next, box))
            return false;
        const float dx = next.anchor_x - previous.anchor_x;
        const float dy = next.anchor_y - previous.anchor_y;
        const float maximum_movement = std::max(box.width, box.height) * 0.35f;
        if (std::sqrt(dx * dx + dy * dy) > maximum_movement)
            return false;
        if (previous.shoulder_width > 1.0f && next.shoulder_width > 1.0f) {
            const float ratio = next.shoulder_width / previous.shoulder_width;
            if (ratio < 0.5f || ratio > 1.8f)
                return false;
        }
        return true;
    }

    static PoseFramingAnchor smooth(const PoseFramingAnchor& old_anchor, const PoseFramingAnchor& raw,
                                    uint64_t now_ns) {
        const uint64_t elapsed = now_ns > old_anchor.timestamp_ns ? now_ns - old_anchor.timestamp_ns : 0;
        const float alpha = std::clamp(1.0f - std::exp(-static_cast<float>(elapsed) / 180000000.0f), 0.12f, 0.55f);
        const auto blend = [alpha](float old_value, float raw_value) {
            return old_value + (raw_value - old_value) * alpha;
        };
        PoseFramingAnchor result = raw;
        result.anchor_x = blend(old_anchor.anchor_x, raw.anchor_x);
        result.anchor_y = blend(old_anchor.anchor_y, raw.anchor_y);
        result.head_center_x = blend(old_anchor.head_center_x, raw.head_center_x);
        result.head_center_y = blend(old_anchor.head_center_y, raw.head_center_y);
        result.estimated_head_top = blend(old_anchor.estimated_head_top, raw.estimated_head_top);
        result.shoulder_center_x = blend(old_anchor.shoulder_center_x, raw.shoulder_center_x);
        result.shoulder_center_y = blend(old_anchor.shoulder_center_y, raw.shoulder_center_y);
        result.shoulder_width = blend(old_anchor.shoulder_width, raw.shoulder_width);
        result.estimated_upper_body_bounds.x =
            blend(old_anchor.estimated_upper_body_bounds.x, raw.estimated_upper_body_bounds.x);
        result.estimated_upper_body_bounds.y =
            blend(old_anchor.estimated_upper_body_bounds.y, raw.estimated_upper_body_bounds.y);
        result.estimated_upper_body_bounds.width =
            blend(old_anchor.estimated_upper_body_bounds.width, raw.estimated_upper_body_bounds.width);
        result.estimated_upper_body_bounds.height =
            blend(old_anchor.estimated_upper_body_bounds.height, raw.estimated_upper_body_bounds.height);
        result.confidence = blend(old_anchor.confidence, raw.confidence);
        result.timestamp_ns = now_ns;
        return result;
    }

    PoseAnchorRuntime runtime_;
};

} // namespace autoframing
