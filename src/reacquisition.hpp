#pragma once

#include "settings.hpp"
#include "tracker.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace autoframing {

inline bool framed_low_confidence_update(TrackingMode mode, const std::vector<PersonTrack>& tracks,
                                         int presenter_track_id, const std::vector<int>& locked_track_ids,
                                         size_t low_confidence_matched_updates) {
    if (mode == TrackingMode::Group)
        return low_confidence_matched_updates > 0;

    return std::any_of(tracks.begin(), tracks.end(), [&](const PersonTrack& track) {
        return track.low_confidence_update &&
               (track.id == presenter_track_id ||
                std::find(locked_track_ids.begin(), locked_track_ids.end(), track.id) != locked_track_ids.end());
    });
}

// This is deliberately independent of OBS and inference so scheduling policy can
// be exercised by unit tests and cannot queue work faster than the worker drains it.
enum class ReacquisitionState {
    Stable,
    Uncertain,
    Reacquiring,
    OcclusionHold,
};

inline const char* reacquisition_state_to_string(ReacquisitionState state) {
    switch (state) {
    case ReacquisitionState::Uncertain:
        return "Uncertain";
    case ReacquisitionState::Reacquiring:
        return "Reacquiring";
    case ReacquisitionState::OcclusionHold:
        return "Occlusion hold";
    case ReacquisitionState::Stable:
    default:
        return "Stable";
    }
}

struct ReacquisitionConfig {
    uint32_t normal_interval_ms = 150;
    uint32_t burst_interval_ms = 75;
    uint32_t minimum_burst_ms = 300;
    uint32_t stable_recovery_ms = 600;
    double inference_safety_multiplier = 1.25;
};

struct ReacquisitionInput {
    uint64_t now_ns = 0;
    bool occlusion_hold = false;
    bool locked_subject_missing = false;
    bool low_confidence_update = false;
    bool stale_detection = false;
    bool recently_lost_recovery = false;
    bool high_confidence_confirmation = false;
    bool detection_update = false;
};

struct ReacquisitionRuntime {
    ReacquisitionState state = ReacquisitionState::Stable;
    const char* reason = "stable tracking";
    uint64_t burst_started_ns = 0;
    uint64_t stable_since_ns = 0;
    uint64_t last_high_confidence_ns = 0;
    uint32_t successful_reacquisitions = 0;
    uint32_t failed_reacquisitions = 0;
    uint32_t last_duration_ms = 0;
};

inline ReacquisitionConfig reacquisition_config_for(bool yolo26m, uint32_t configured_interval_ms) {
    ReacquisitionConfig config;
    config.normal_interval_ms = std::max<uint32_t>(16, configured_interval_ms);
    config.burst_interval_ms = yolo26m ? 120 : 75;
    config.stable_recovery_ms = yolo26m ? 800 : 600;
    return config;
}

inline bool reacquisition_requested(const ReacquisitionInput& input) {
    return input.occlusion_hold || input.locked_subject_missing || input.low_confidence_update ||
           input.stale_detection || input.recently_lost_recovery;
}

inline const char* reacquisition_reason_for(const ReacquisitionInput& input) {
    if (input.locked_subject_missing)
        return "locked subject missing";
    if (input.occlusion_hold)
        return "occlusion hold";
    if (input.recently_lost_recovery)
        return "recently lost-track recovery";
    if (input.low_confidence_update)
        return "low-confidence track update";
    if (input.stale_detection)
        return "stale detector result";
    return "stable tracking";
}

inline void update_reacquisition_runtime(ReacquisitionRuntime& runtime, const ReacquisitionConfig& config,
                                         const ReacquisitionInput& input) {
    const bool requested = reacquisition_requested(input);
    if (requested) {
        if (runtime.state == ReacquisitionState::Stable) {
            runtime.burst_started_ns = input.now_ns;
        }
        // Any renewed request restarts recovery, including one during recovery.
        runtime.stable_since_ns = 0;
        runtime.state = input.occlusion_hold ? ReacquisitionState::OcclusionHold : ReacquisitionState::Reacquiring;
        runtime.reason = reacquisition_reason_for(input);
        return;
    }

    if (input.high_confidence_confirmation) {
        runtime.last_high_confidence_ns = input.now_ns;
        if (runtime.stable_since_ns == 0)
            runtime.stable_since_ns = input.now_ns;
    } else if (input.detection_update) {
        // This runs every frame; results arrive far less often. Only a new result
        // that fails confirmation breaks recovery.
        runtime.stable_since_ns = 0;
    }

    if (runtime.state == ReacquisitionState::Stable) {
        runtime.reason = "stable tracking";
        return;
    }

    const uint64_t burst_age_ms = runtime.burst_started_ns == 0 || input.now_ns < runtime.burst_started_ns
                                      ? 0
                                      : (input.now_ns - runtime.burst_started_ns) / 1000000ULL;
    const uint64_t stable_age_ms = runtime.stable_since_ns == 0 || input.now_ns < runtime.stable_since_ns
                                       ? 0
                                       : (input.now_ns - runtime.stable_since_ns) / 1000000ULL;
    if (input.high_confidence_confirmation && stable_age_ms >= config.stable_recovery_ms &&
        burst_age_ms >= config.minimum_burst_ms) {
        runtime.last_duration_ms = static_cast<uint32_t>(burst_age_ms);
        ++runtime.successful_reacquisitions;
        runtime.state = ReacquisitionState::Stable;
        runtime.reason = "stable tracking";
        runtime.burst_started_ns = 0;
        runtime.stable_since_ns = 0;
    } else {
        runtime.state = ReacquisitionState::Uncertain;
        runtime.reason = "awaiting stable confirmations";
    }
}

inline uint32_t effective_detection_interval_ms(const ReacquisitionConfig& config, const ReacquisitionRuntime& runtime,
                                                double smoothed_inference_ms, bool* budget_limited = nullptr) {
    const uint32_t requested =
        runtime.state == ReacquisitionState::Stable ? config.normal_interval_ms : config.burst_interval_ms;
    const double safe = std::max(0.0, smoothed_inference_ms) * config.inference_safety_multiplier;
    const uint32_t effective = std::max<uint32_t>(requested, static_cast<uint32_t>(safe + 0.999));
    if (budget_limited != nullptr)
        *budget_limited = effective > requested;
    return effective;
}

} // namespace autoframing
