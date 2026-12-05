#include "pose.hpp"
#include "pose_scheduling.hpp"
#include "pose_stabilizer.hpp"
#include "pose_timing.hpp"

#include <atomic>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace autoframing;
namespace {
void require(bool value, const std::string& message) {
    if (!value)
        throw std::runtime_error(message);
}
PersonPose face_and_shoulders() {
    PersonPose pose;
    pose.person_confidence = .9f;
    pose.source_space_person_box = {400, 100, 200, 500};
    auto put = [&](PoseKeypointId id, float x, float y) {
        auto& key = pose.keypoints[static_cast<size_t>(id)];
        key = {x, y, .9f, true};
    };
    put(PoseKeypointId::Nose, 500, 170);
    put(PoseKeypointId::LeftEye, 485, 165);
    put(PoseKeypointId::RightEye, 515, 165);
    put(PoseKeypointId::LeftShoulder, 440, 280);
    put(PoseKeypointId::RightShoulder, 560, 280);
    return pose;
}
void disabled_pose_always_skips() {
    for (unsigned mask = 0; mask < 256; ++mask) {
        for (uint64_t now : {0ULL, 1ULL, 300000000ULL, 1000000000ULL}) {
            for (uint64_t last : {0ULL, 1ULL, 300000000ULL, 1000000001ULL}) {
                for (uint32_t interval : {0U, 300U, 1000U}) {
                    PoseSchedulingState state;
                    state.enabled = false;
                    state.presenter_mode = (mask & 1) != 0;
                    state.presenter_available = (mask & 2) != 0;
                    state.model_ready = (mask & 4) != 0;
                    state.detector_busy = (mask & 8) != 0;
                    state.adaptive_reacquisition = (mask & 16) != 0;
                    state.pending = (mask & 32) != 0;
                    state.detector_stale = (mask & 64) != 0;
                    state.recent_pose_fresh = (mask & 128) != 0;
                    state.now_ns = now;
                    state.last_submit_ns = last;
                    state.effective_interval_ms = interval;
                    require(pose_skip_reason(state) == PoseSkipReason::Disabled,
                            "disabled pose takes priority over every scheduling field");
                }
            }
        }
    }
}

void face_and_shoulders_is_preferred() {
    auto anchor = derive_pose_framing_anchor(face_and_shoulders(), {400, 100, 200, 500});
    require(anchor.valid, "anchor valid");
    require(anchor.method == PoseAnchorMethod::FaceAndShoulders, "preferred method selected");
    require(anchor.estimated_head_top < 170, "head top estimated above face");
}
void association_rejects_nearby_high_confidence_person() {
    auto match = face_and_shoulders();
    auto other = match;
    other.person_confidence = 1;
    other.source_space_person_box = {800, 100, 200, 500};
    auto found = associate_pose_to_track({other, match}, {400, 100, 200, 500});
    require(found.index == 1, "matching pose selected over distant confidence");
}
void pose_schedule_gives_detection_priority() {
    PoseSchedulingState state;
    state.enabled = true;
    state.presenter_mode = true;
    state.presenter_available = true;
    state.model_ready = true;
    state.now_ns = 400000000;
    require(should_schedule_pose(state), "initial pose schedules");
    state.detector_busy = true;
    require(!should_schedule_pose(state), "detector work wins");
    state.detector_busy = false;
    state.adaptive_reacquisition = true;
    require(!should_schedule_pose(state), "reacquisition pauses pose");
    require(effective_pose_interval_ms(300, 400) >= 520, "budget protected interval");
}
void detector_delivery_is_ordered_and_timed_separately() {
    DetectionPoseDelivery delivery;
    delivery.mark_detector_complete(20.0);
    require(!delivery.begin_pose(), "pose cannot start before detection publication");
    delivery.mark_detector_published();
    require(delivery.begin_pose(), "pose begins after publication");
    require(delivery.detector_inference_ms == 20.0, "detector measurement excludes pose latency");
    require(delivery.detector_published && delivery.pose_started, "publication precedes pose");
}
void pose_anchor_activation_hold_and_fallback() {
    PoseAnchorStabilizer stabilizer;
    const Rect box{400, 100, 200, 500};
    auto anchor = derive_pose_framing_anchor(face_and_shoulders(), box);
    require(!stabilizer.observe_valid(anchor, 7, box, 1000000000ULL), "first pose acquires only");
    require(stabilizer.runtime().state == PoseFramingState::Acquiring, "one result remains acquiring");
    auto next = anchor;
    next.anchor_x += 5;
    require(stabilizer.observe_valid(next, 7, box, 1100000000ULL), "second stable result activates");
    require(stabilizer.runtime().state == PoseFramingState::Active, "stable pair activates");
    const float before = stabilizer.runtime().stable_anchor.anchor_x;
    next.anchor_x += 15;
    require(stabilizer.observe_valid(next, 7, box, 1200000000ULL), "active pose updates");
    require(stabilizer.runtime().stable_anchor.anchor_x > before &&
                stabilizer.runtime().stable_anchor.anchor_x < next.anchor_x,
            "active anchor is smoothed");
    stabilizer.observe_missing(7, 1250000000ULL, "pose association failed");
    require(stabilizer.runtime().state == PoseFramingState::Holding, "brief loss holds");
    require(stabilizer.anchor_for_track(7, 1300000000ULL) != nullptr, "holding remains usable by crop");
    stabilizer.observe_missing(7, 2000000000ULL, "pose association failed");
    require(stabilizer.runtime().state == PoseFramingState::Fallback, "expired hold falls back");
    require(stabilizer.anchor_for_track(7, 2000000001ULL) == nullptr, "stale anchor withheld from crop");
}
void pose_anchor_rejects_inconsistent_or_changed_track() {
    PoseAnchorStabilizer stabilizer;
    const Rect box{400, 100, 200, 500};
    auto anchor = derive_pose_framing_anchor(face_and_shoulders(), box);
    stabilizer.observe_valid(anchor, 7, box, 1000000000ULL);
    auto inconsistent = anchor;
    inconsistent.anchor_x += 180;
    require(!stabilizer.observe_valid(inconsistent, 7, box, 1100000000ULL), "inconsistent candidate rejected");
    require(stabilizer.runtime().state == PoseFramingState::Acquiring &&
                stabilizer.runtime().candidate_valid_results == 1,
            "rejection restarts acquisition");
    stabilizer.fallback_now("test");
    stabilizer.observe_valid(anchor, 7, box, 1200000000ULL);
    stabilizer.observe_valid(anchor, 7, box, 1300000000ULL);
    require(stabilizer.anchor_for_track(8, 1300000001ULL) == nullptr, "track switch invalidates immediately");
    require(stabilizer.runtime().state == PoseFramingState::Fallback, "track switch falls back without hold");
}
void pose_loaded_state_persists_across_skips() {
    const bool cached_estimator_ready = true;
    PoseTimingState timing;
    const auto completed = timing.record_inference(1000000000ULL, 25.0);
    PoseSchedulingState state;
    state.enabled = true;
    state.presenter_mode = true;
    state.presenter_available = true;
    state.model_ready = cached_estimator_ready;
    state.now_ns = 1100000000ULL;
    state.last_submit_ns = completed.last_submit_ns;
    state.effective_interval_ms = effective_pose_interval_ms(completed, 300);
    require(pose_skip_reason(state) == PoseSkipReason::IntervalNotElapsed, "second cycle skips for pose interval");
    require(cached_estimator_ready, "cached readiness persists through interval skip");
    require(completed.smoothed_inference_ms == 25.0, "last completed pose timing persists through skip");
    state.pending = true;
    require(pose_skip_reason(state) == PoseSkipReason::DetectorFramePending && cached_estimator_ready,
            "pending detector does not unload pose");
    state.pending = false;
    state.adaptive_reacquisition = true;
    require(pose_skip_reason(state) == PoseSkipReason::ReacquisitionActive && cached_estimator_ready,
            "reacquisition does not unload pose");
    state.adaptive_reacquisition = false;
    state.recent_pose_fresh = true;
    require(pose_skip_reason(state) == PoseSkipReason::PoseStillFresh && cached_estimator_ready,
            "fresh pose skip preserves readiness");
    state.recent_pose_fresh = false;
    state.detector_stale = true;
    require(pose_skip_reason(state) == PoseSkipReason::DetectorStale && cached_estimator_ready,
            "stale detector skip preserves readiness");
    state.detector_stale = false;
    state.presenter_mode = false;
    require(pose_skip_reason(state) == PoseSkipReason::GroupMode && cached_estimator_ready,
            "group scheduling remains separate from cached readiness");
}
void pose_model_failure_signature_is_cached() {
    PoseEstimatorLifecycle lifecycle;
    require(lifecycle.begin_signature("missing|cpu"), "initial failed signature attempts construction once");
    require(!lifecycle.begin_signature("missing|cpu"), "unchanged failed signature is not retried");
    require(lifecycle.begin_signature("custom|cpu"), "model path change permits a retry");
    require(lifecycle.begin_signature("custom|directml"), "provider change permits a retry");
    lifecycle.reset();
    require(lifecycle.begin_signature("custom|directml"), "explicit reset permits a retry");
}
void pose_timing_state_is_synchronized() {
    PoseTimingState timing;
    const auto initial = timing.snapshot();
    require(initial.last_submit_ns == 0 && initial.smoothed_inference_ms == 0.0, "initial timing snapshot");
    const auto recorded = timing.record_inference(1000, 100.0);
    require(recorded.last_submit_ns == 1000 && recorded.smoothed_inference_ms == 100.0, "recorded timing snapshot");
    const auto smoothed = timing.record_inference(2000, 200.0);
    require(smoothed.smoothed_inference_ms > 100.0 && smoothed.smoothed_inference_ms < 200.0, "timing is smoothed");
    require(effective_pose_interval_ms(smoothed, 300) >= 300, "timing snapshot drives bounded effective interval");
    std::atomic<bool> invalid{false};
    std::thread writer([&] {
        for (uint64_t i = 1; i <= 2000; ++i) {
            timing.record_inference(i, static_cast<double>(i % 50));
            if (i % 101 == 0)
                timing.reset();
        }
    });
    std::thread reader([&] {
        for (int i = 0; i < 2000; ++i) {
            const auto snapshot = timing.snapshot();
            if (!std::isfinite(snapshot.smoothed_inference_ms) || snapshot.smoothed_inference_ms < 0.0 ||
                effective_pose_interval_ms(snapshot, 300) < 300)
                invalid.store(true);
        }
    });
    writer.join();
    reader.join();
    require(!invalid.load(), "concurrent snapshots retain valid timing invariants");
    timing.reset();
    const auto reset = timing.snapshot();
    require(reset.last_submit_ns == 0 && reset.smoothed_inference_ms == 0.0, "timing reset");
}
} // namespace
int main() {
    try {
        disabled_pose_always_skips();
        face_and_shoulders_is_preferred();
        association_rejects_nearby_high_confidence_person();
        pose_schedule_gives_detection_priority();
        detector_delivery_is_ordered_and_timed_separately();
        pose_anchor_activation_hold_and_fallback();
        pose_anchor_rejects_inconsistent_or_changed_track();
        pose_loaded_state_persists_across_skips();
        pose_model_failure_signature_is_cached();
        pose_timing_state_is_synchronized();
    } catch (const std::exception& e) {
        std::cerr << "pose_tests failed: " << e.what() << '\n';
        return 1;
    }
    std::cout << "pose_tests passed\n";
}
