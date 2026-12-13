#include "tracker/bytetrack_tracker.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace autoframing;

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

Detection detection(Rect box, float confidence) {
    Detection result;
    result.box = box;
    result.confidence = confidence;
    result.class_id = 0;
    return result;
}

ByteTrackConfig test_config() {
    ByteTrackConfig config;
    config.track_high_thresh = 0.50f;
    config.track_low_thresh = 0.10f;
    config.new_track_thresh = 0.60f;
    config.match_thresh = 0.20f;
    config.track_buffer_frames = 2;
    return config;
}

std::vector<int> sorted_ids(const std::vector<PersonTrack>& tracks) {
    std::vector<int> ids;
    ids.reserve(tracks.size());
    for (const PersonTrack& track : tracks) {
        ids.push_back(track.id);
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

PersonTrack debug_track_by_id(const ByteTrackTracker& tracker, int id) {
    for (const PersonTrack& track : tracker.debug_tracks()) {
        if (track.id == id) {
            return track;
        }
    }
    throw std::runtime_error("debug track id not found");
}

void invalid_confidence_never_creates_tracks() {
    const Detection valid = detection({100.0f, 100.0f, 60.0f, 160.0f}, 0.90f);
    const Detection oversized = detection({400.0f, 100.0f, 60.0f, 160.0f}, 1.50f);
    for (const float confidence : {0.0f, 1.0f}) {
        require(valid_detection(detection(valid.box, confidence)), "confidence endpoints are valid");
    }
    const float infinity = std::numeric_limits<float>::infinity();
    for (const float confidence :
         {std::nextafter(1.0f, infinity), 1.5f, -0.1f, std::numeric_limits<float>::quiet_NaN(), infinity, -infinity}) {
        require(!valid_detection(detection(valid.box, confidence)), "out-of-range or nonfinite confidence is invalid");
    }

    ByteTrackTracker byte_tracker(test_config());
    IouTracker iou_tracker;
    for (Tracker* tracker : {static_cast<Tracker*>(&byte_tracker), static_cast<Tracker*>(&iou_tracker)}) {
        require(tracker->update({oversized}, 1).empty(), "an oversized confidence cannot create a track");
        const auto tracks = tracker->update({valid, oversized}, 2);
        require(tracks.size() == 1 && tracks.front().box.x == valid.box.x &&
                    tracks.front().confidence == valid.confidence,
                "only the valid detection creates a track");
    }
}

void stable_id_across_moving_detections() {
    ByteTrackTracker tracker(test_config());

    std::vector<PersonTrack> tracks = tracker.update({detection({100.0f, 100.0f, 60.0f, 160.0f}, 0.90f)}, 1);
    require(tracks.size() == 1, "first moving detection creates one track");
    const int id = tracks.front().id;

    for (int frame = 2; frame <= 8; ++frame) {
        const float x = 100.0f + static_cast<float>(frame - 1) * 6.0f;
        tracks = tracker.update({detection({x, 100.0f, 60.0f, 160.0f}, 0.88f)}, static_cast<uint64_t>(frame));
        require(tracks.size() == 1, "moving detection keeps one active track");
        require(tracks.front().id == id, "moving detection keeps the same track id");
        require(tracks.front().state == TrackState::Tracked || tracks.front().state == TrackState::New,
                "moving track is active");
    }
}

void low_confidence_recovery_keeps_same_id() {
    ByteTrackTracker tracker(test_config());

    std::vector<PersonTrack> tracks = tracker.update({detection({120.0f, 90.0f, 70.0f, 170.0f}, 0.92f)}, 1);
    require(tracks.size() == 1, "initial high-score detection creates a track");
    const int id = tracks.front().id;

    tracks = tracker.update({detection({123.0f, 90.0f, 70.0f, 170.0f}, 0.18f)}, 2);
    require(tracks.size() == 1, "low-score detection keeps the track active");
    require(tracks.front().id == id, "low-score detection keeps the same id");
    require(tracks.front().confidence < 0.50f, "low-score detection confidence is preserved");
    require(tracker.lost_track_count() == 0, "low-score recovery does not mark the track lost");
}

void lost_track_is_removed_after_buffer() {
    ByteTrackConfig config = test_config();
    config.occlusion_hold_ms = 100;
    config.locked_occlusion_hold_ms = 100;
    ByteTrackTracker tracker(config);
    constexpr uint64_t start_ns = 1000000000ULL;

    std::vector<PersonTrack> tracks = tracker.update({detection({80.0f, 70.0f, 50.0f, 150.0f}, 0.90f)}, start_ns);
    require(tracks.size() == 1, "initial detection creates a buffered track");

    tracks = tracker.update({}, start_ns + 150000000ULL);
    require(tracks.empty(), "first missing frame past hold hides the track from active output");
    require(tracker.lost_track_count() == 1, "first missing frame marks the track lost");

    tracks = tracker.update({}, start_ns + 160000000ULL);
    require(tracks.empty(), "second missing frame keeps the track inactive");
    require(tracker.lost_track_count() == 1, "track remains lost through the configured buffer");

    tracks = tracker.update({}, start_ns + 170000000ULL);
    require(tracks.empty(), "third missing frame has no active track");
    require(tracker.lost_track_count() == 0, "track is removed after exceeding the buffer");
    require(tracker.debug_tracks().empty(), "removed track is absent from debug tracks");
}

void active_track_low_confidence_does_not_create_new_tracks() {
    ByteTrackTracker tracker(test_config());

    std::vector<PersonTrack> tracks = tracker.update({detection({120.0f, 90.0f, 70.0f, 170.0f}, 0.08f)}, 1);

    require(tracks.empty(), "active-only low confidence detection does not create a new track");
    require(tracker.debug_tracks().empty(), "active-only low confidence detection leaves tracker empty");
    require(tracker.diagnostics().low_confidence_matched_updates == 0,
            "unmatched low confidence detection is not counted as an update");
}

void candidate_floor_accepts_low_candidates_without_new_ids() {
    ByteTrackTracker tracker(test_config());
    const std::vector<PersonTrack> tracks = tracker.update({detection({120.0f, 90.0f, 70.0f, 170.0f}, 0.06f)}, 1);
    require(tracks.empty(), "a 0.06 candidate cannot create a new track");
    require(tracker.diagnostics().low_confidence_candidates == 1,
            "a 0.06 candidate reaches ByteTrack diagnostics instead of being pre-filtered");
}

void far_low_confidence_candidate_does_not_hijack_track() {
    ByteTrackTracker tracker(test_config());
    std::vector<PersonTrack> tracks = tracker.update({detection({120.0f, 90.0f, 70.0f, 170.0f}, 0.92f)}, 1);
    const int id = tracks.front().id;
    tracks = tracker.update({detection({700.0f, 90.0f, 70.0f, 170.0f}, 0.08f)}, 2);
    require(tracks.size() == 1 && tracks.front().id == id, "far low-confidence candidate cannot replace active id");
    require(!tracks.front().low_confidence_update, "far candidate is rejected by strict spatial matching");
}

void active_track_low_confidence_can_update_existing_track() {
    ByteTrackTracker tracker(test_config());

    std::vector<PersonTrack> tracks = tracker.update({detection({120.0f, 90.0f, 70.0f, 170.0f}, 0.92f)}, 1);
    require(tracks.size() == 1, "initial high-score detection creates a track before active low update");
    const int id = tracks.front().id;

    tracks = tracker.update({detection({124.0f, 92.0f, 70.0f, 170.0f}, 0.08f)}, 2);

    require(tracks.size() == 1, "active-only low confidence detection updates an existing track");
    require(tracks.front().id == id, "active-only low confidence update keeps the same id");
    require(tracks.front().low_confidence_update, "active-only update is marked low confidence");
    require(tracks.front().confidence < 0.10f, "active-only update stores the low confidence score");
    require(tracker.diagnostics().low_confidence_matched_updates == 1,
            "active-only low confidence update increments diagnostics");
}

void locked_track_low_confidence_is_more_tolerant_than_normal_matching() {
    ByteTrackTracker tracker(test_config());

    std::vector<PersonTrack> tracks = tracker.update({detection({120.0f, 90.0f, 70.0f, 170.0f}, 0.92f)}, 1);
    require(tracks.size() == 1, "initial high-score detection creates a track before locked low update");
    const int id = tracks.front().id;

    tracks = tracker.update({detection({126.0f, 94.0f, 70.0f, 170.0f}, 0.05f)}, 2);
    require(tracks.size() == 1, "unlocked very low detection leaves the existing track in hold");
    require(tracks.front().id == id, "unlocked very low detection does not create a replacement");
    require(!tracks.front().low_confidence_update, "unlocked very low detection does not update the track");
    require(tracker.diagnostics().low_confidence_matched_updates == 0,
            "unlocked very low detection is not counted as matched");

    TrackerUpdateOptions options;
    options.allow_new_tracks = false;
    options.locked_track_ids = {id};

    tracks = tracker.update({detection({128.0f, 96.0f, 70.0f, 170.0f}, 0.05f)}, 3, options);
    require(tracks.size() == 1, "locked very low detection updates the locked track");
    require(tracks.front().id == id, "locked very low detection keeps the same id");
    require(tracks.front().low_confidence_update, "locked update is marked low confidence");
    require(tracks.front().confidence < 0.08f, "locked update stores the very low confidence score");
    require(tracker.diagnostics().low_confidence_matched_updates == 1,
            "locked low confidence update increments diagnostics");
}

void new_person_gets_new_id() {
    ByteTrackTracker tracker(test_config());

    std::vector<PersonTrack> tracks = tracker.update({detection({60.0f, 80.0f, 50.0f, 150.0f}, 0.90f)}, 1);
    require(tracks.size() == 1, "first person creates one track");
    const int first_id = tracks.front().id;

    tracks = tracker.update(
        {
            detection({64.0f, 80.0f, 50.0f, 150.0f}, 0.90f),
            detection({260.0f, 82.0f, 50.0f, 150.0f}, 0.91f),
        },
        2);
    require(tracks.size() == 2, "second person creates a second active track");

    const std::vector<int> ids = sorted_ids(tracks);
    require(ids.front() == first_id, "original person keeps the original id");
    require(ids.back() != first_id, "new person receives a new id");
}

void two_person_near_crossing_smoke() {
    ByteTrackConfig config = test_config();
    config.match_thresh = 0.10f;
    ByteTrackTracker tracker(config);

    std::vector<PersonTrack> tracks = tracker.update(
        {
            detection({80.0f, 90.0f, 46.0f, 150.0f}, 0.90f),
            detection({260.0f, 90.0f, 46.0f, 150.0f}, 0.91f),
        },
        1);
    require(tracks.size() == 2, "near crossing starts with two tracks");
    const std::vector<int> original_ids = sorted_ids(tracks);

    for (int frame = 2; frame <= 6; ++frame) {
        const float left_x = 80.0f + static_cast<float>(frame - 1) * 18.0f;
        const float right_x = 260.0f - static_cast<float>(frame - 1) * 18.0f;
        tracks = tracker.update(
            {
                detection({left_x, 90.0f, 46.0f, 150.0f}, 0.88f),
                detection({right_x, 90.0f, 46.0f, 150.0f}, 0.89f),
            },
            static_cast<uint64_t>(frame));
        require(tracks.size() == 2, "near crossing keeps two active tracks");
        require(sorted_ids(tracks) == original_ids, "near crossing does not create replacement ids");
    }
}

void locked_track_blocks_new_subjects() {
    ByteTrackTracker tracker(test_config());

    std::vector<PersonTrack> tracks = tracker.update({detection({60.0f, 80.0f, 50.0f, 150.0f}, 0.90f)}, 1);
    require(tracks.size() == 1, "initial subject creates one track before locking");
    const int locked_id = tracks.front().id;

    TrackerUpdateOptions options;
    options.allow_new_tracks = false;
    options.locked_track_ids = {locked_id};

    tracks = tracker.update(
        {
            detection({64.0f, 80.0f, 50.0f, 150.0f}, 0.90f),
            detection({260.0f, 82.0f, 50.0f, 150.0f}, 0.95f),
        },
        2, options);

    require(tracks.size() == 1, "locked tracker returns only the locked subject");
    require(tracks.front().id == locked_id, "locked subject keeps the same id");
    require(tracker.debug_tracks().size() == 1, "locked tracker does not create a new track");
}

void predict_keeps_active_track_without_incrementing_missed_frames() {
    ByteTrackTracker tracker(test_config());
    constexpr uint64_t start_ns = 1000000000ULL;
    constexpr uint64_t detection_step_ns = 150000000ULL;
    constexpr uint64_t prediction_step_ns = 50000000ULL;

    std::vector<PersonTrack> tracks = tracker.update({detection({100.0f, 100.0f, 60.0f, 160.0f}, 0.90f)}, start_ns);
    require(tracks.size() == 1, "initial detection creates one track before prediction");
    const int id = tracks.front().id;

    tracks = tracker.update({detection({130.0f, 100.0f, 60.0f, 160.0f}, 0.90f)}, start_ns + detection_step_ns);
    require(tracks.size() == 1 && tracks.front().id == id, "second detection keeps the same track before prediction");
    const float before_center_x = tracks.front().box.center_x();

    tracks = tracker.predict(start_ns + detection_step_ns + prediction_step_ns);
    require(tracks.size() == 1, "predict returns the active track");
    require(tracks.front().id == id, "predict keeps the same track id");
    require(tracks.front().box.center_x() > before_center_x, "predict advances the active track box");

    const PersonTrack debug_track = debug_track_by_id(tracker, id);
    require(debug_track.missed_frames == 0, "predict does not increment missed frames");
    require(debug_track.state == TrackState::Tracked || debug_track.state == TrackState::New,
            "predict keeps track active");
    require(tracker.lost_track_count() == 0, "predict does not mark the track lost");
}

void stale_prediction_guard_holds_track_without_marking_lost() {
    ByteTrackConfig config = test_config();
    config.prediction_drift_guard_ms = 200;
    config.prediction_hold_ms = 400;
    ByteTrackTracker tracker(config);
    constexpr uint64_t start_ns = 1000000000ULL;
    constexpr uint64_t detection_step_ns = 100000000ULL;

    std::vector<PersonTrack> tracks = tracker.update({detection({100.0f, 100.0f, 60.0f, 160.0f}, 0.90f)}, start_ns);
    require(tracks.size() == 1, "initial stale-guard detection creates one track");
    const int id = tracks.front().id;

    tracks = tracker.update({detection({140.0f, 100.0f, 60.0f, 160.0f}, 0.90f)}, start_ns + detection_step_ns);
    require(tracks.size() == 1 && tracks.front().id == id, "second stale-guard detection keeps the same id");

    tracks = tracker.predict(start_ns + detection_step_ns + 100000000ULL);
    require(tracks.size() == 1, "fresh prediction returns the active track");
    const float guarded_center_x = tracks.front().box.center_x();

    tracks = tracker.predict(start_ns + detection_step_ns + 900000000ULL);
    require(tracks.size() == 1, "stale prediction still returns the active track");
    require(tracks.front().id == id, "stale prediction keeps the same track id");
    require(std::fabs(tracks.front().box.center_x() - guarded_center_x) < 0.01f,
            "stale prediction holds the last predicted box");

    const PersonTrack debug_track = debug_track_by_id(tracker, id);
    require(debug_track.missed_frames == 0, "stale prediction does not increment missed frames");
    require(debug_track.state == TrackState::Tracked || debug_track.state == TrackState::New,
            "stale prediction keeps track active");
    require(tracker.lost_track_count() == 0, "stale prediction does not mark the track lost");
}

void update_with_no_detections_enters_occlusion_hold_after_prediction() {
    ByteTrackTracker tracker(test_config());
    constexpr uint64_t start_ns = 1000000000ULL;

    std::vector<PersonTrack> tracks = tracker.update({detection({100.0f, 100.0f, 60.0f, 160.0f}, 0.90f)}, start_ns);
    require(tracks.size() == 1, "initial detection creates one track before missing update");
    const int id = tracks.front().id;

    tracks = tracker.predict(start_ns + 16000000ULL);
    require(tracks.size() == 1, "predict keeps the track visible before missing update");
    require(debug_track_by_id(tracker, id).missed_frames == 0,
            "predict leaves missed frames unchanged before missing update");

    tracks = tracker.update({}, start_ns + 32000000ULL);
    require(tracks.size() == 1, "empty detector update briefly holds the track after prediction");
    require(tracks.front().id == id, "occlusion hold keeps the same track id");
    require(tracks.front().occlusion_hold, "empty detector update marks the track in occlusion hold");
    require(tracker.lost_track_count() == 0, "empty detector update does not immediately mark the track lost");
    const PersonTrack debug_track = debug_track_by_id(tracker, id);
    require(debug_track.missed_frames == 1, "empty detector update increments missed frames once");
    require(debug_track.state == TrackState::Tracked, "empty detector update keeps the held track tracked");
    require(tracker.diagnostics().occlusion_hold_active, "occlusion hold is reported in diagnostics");
}

void occlusion_hold_releases_subject_after_timeout() {
    ByteTrackConfig config = test_config();
    config.occlusion_hold_ms = 100;
    config.locked_occlusion_hold_ms = 100;
    ByteTrackTracker tracker(config);
    constexpr uint64_t start_ns = 1000000000ULL;

    std::vector<PersonTrack> tracks = tracker.update({detection({100.0f, 100.0f, 60.0f, 160.0f}, 0.90f)}, start_ns);
    require(tracks.size() == 1, "initial detection creates one track before hold timeout");

    tracks = tracker.update({}, start_ns + 50000000ULL);
    require(tracks.size() == 1, "short occlusion keeps the track alive");
    require(tracks.front().occlusion_hold, "short occlusion reports hold");

    tracks = tracker.update({}, start_ns + 150000000ULL);
    require(tracks.empty(), "occlusion hold releases the subject after timeout");
    require(tracker.lost_track_count() == 1, "released subject moves to lost state");
    require(!tracker.diagnostics().occlusion_hold_active, "hold diagnostics clear after timeout");
}

void subject_lock_filters_predicted_tracks() {
    ByteTrackTracker tracker(test_config());
    constexpr uint64_t start_ns = 1000000000ULL;

    std::vector<PersonTrack> tracks = tracker.update(
        {
            detection({60.0f, 80.0f, 50.0f, 150.0f}, 0.90f),
            detection({260.0f, 82.0f, 50.0f, 150.0f}, 0.95f),
        },
        start_ns);
    require(tracks.size() == 2, "two subjects create two tracks before locked prediction");

    const int locked_id = sorted_ids(tracks).front();
    TrackerUpdateOptions options;
    options.allow_new_tracks = false;
    options.locked_track_ids = {locked_id};

    tracks = tracker.predict(start_ns + 16000000ULL, options);
    require(tracks.size() == 1, "locked predict returns only the locked subject");
    require(tracks.front().id == locked_id, "locked predict keeps the locked id");
    require(tracker.debug_tracks().size() == 2, "locked predict does not create or remove tracks");
}

void iou_predict_returns_active_tracks_and_respects_lock_options() {
    IouTracker tracker;
    std::vector<PersonTrack> tracks = tracker.update(
        {
            detection({40.0f, 50.0f, 40.0f, 120.0f}, 0.85f),
            detection({180.0f, 52.0f, 40.0f, 120.0f}, 0.86f),
        },
        1);
    require(tracks.size() == 2, "IoU update creates two active tracks before prediction");

    tracks = tracker.predict(2);
    require(tracks.size() == 2, "IoU predict returns active tracks unchanged");

    const int locked_id = sorted_ids(tracks).back();
    TrackerUpdateOptions options;
    options.allow_new_tracks = false;
    options.locked_track_ids = {locked_id};

    tracks = tracker.predict(3, options);
    require(tracks.size() == 1, "IoU predict respects locked track ids");
    require(tracks.front().id == locked_id, "IoU predict returns the requested locked id");

    tracks = tracker.update({}, 4);
    require(tracks.empty(), "IoU empty update still hides active tracks");
    require(tracker.lost_track_count() == 2, "IoU empty update still marks tracks lost");
}

void tracker_boundaries_reject_malformed_detections() {
    const std::vector<Detection> malformed = {
        detection({std::numeric_limits<float>::quiet_NaN(), 100.0f, 60.0f, 160.0f}, 0.90f),
        detection({std::numeric_limits<float>::infinity(), 100.0f, 60.0f, 160.0f}, 0.90f),
        detection({100.0f, 100.0f, -std::numeric_limits<float>::infinity(), 160.0f}, 0.90f),
        detection({100.0f, 100.0f, 0.0f, 160.0f}, 0.90f),
        detection({100.0f, 100.0f, 60.0f, -1.0f}, 0.90f),
        detection({100.0f, 100.0f, 60.0f, 160.0f}, std::numeric_limits<float>::quiet_NaN()),
    };

    ByteTrackTracker byte_tracker(test_config());
    require(byte_tracker.update(malformed, 1).empty(), "ByteTrack rejects malformed detections before new tracks");
    require(byte_tracker.debug_tracks().empty(), "ByteTrack malformed detections create no tracks");

    IouTracker iou_tracker;
    require(iou_tracker.update(malformed, 1).empty(), "IoU tracker rejects malformed detections before new tracks");
    require(iou_tracker.debug_tracks().empty(), "IoU malformed detections create no tracks");

    std::vector<PersonTrack> byte_tracks = byte_tracker.update({detection({100.0f, 100.0f, 60.0f, 160.0f}, 0.90f)}, 2);
    require(byte_tracks.size() == 1, "ByteTrack valid detection still creates a track");
    const int byte_id = byte_tracks.front().id;
    byte_tracks = byte_tracker.update({malformed.front(), detection({106.0f, 100.0f, 60.0f, 160.0f}, 0.90f)}, 3);
    require(byte_tracks.size() == 1 && byte_tracks.front().id == byte_id,
            "ByteTrack ignores malformed detections mixed with a valid update");
    require(byte_tracks.front().box.finite() && std::isfinite(byte_tracks.front().confidence),
            "ByteTrack emits only finite tracks");

    std::vector<PersonTrack> iou_tracks = iou_tracker.update({detection({100.0f, 100.0f, 60.0f, 160.0f}, 0.90f)}, 2);
    require(iou_tracks.size() == 1, "IoU valid detection still creates a track");
    const int iou_id = iou_tracks.front().id;
    iou_tracks = iou_tracker.update({malformed.front(), detection({106.0f, 100.0f, 60.0f, 160.0f}, 0.90f)}, 3);
    require(iou_tracks.size() == 1 && iou_tracks.front().id == iou_id,
            "IoU tracker ignores malformed detections mixed with a valid update");
    require(iou_tracks.front().box.finite() && std::isfinite(iou_tracks.front().confidence),
            "IoU tracker emits only finite tracks");
}

Detection centered_detection(float x, float y, float width, float height, float confidence = 0.95f) {
    return detection({x - width / 2, y - height / 2, width, height}, confidence);
}

float box_center_x(const Rect& box) { return box.x + box.width / 2; }

void stale_burst_uses_capture_interval() {
    constexpr uint64_t ms = 1000000;
    auto config = test_config();
    config.detection_result_latency_ms = 2300;
    ByteTrackTracker tracker(config);
    const auto first = tracker.update_at({centered_detection(500, 350, 180, 420)}, 1000 * ms, 3390 * ms);
    require(first.size() == 1, "T1 first stale result creates one track");
    const int id = first.front().id;
    const auto second = tracker.update_at({centered_detection(520, 345, 169, 396)}, 1167 * ms, 3423 * ms);
    require(second.size() == 1 && second.front().id == id, "T1 second stale result matches the existing track");
    const auto predicted = tracker.predict(3456 * ms);
    require(predicted.size() == 1 && predicted.front().id == id, "T1 prediction retains the existing track");
    const float scale = config.delayed_correction_velocity_gain * 33.0f / 167.0f;
    require(std::abs(box_center_x(predicted.front().box) - box_center_x(second.front().box) - 20 * scale) < 0.001f,
            "T1 centre velocity uses the 167 ms capture interval");
    require(std::abs(predicted.front().box.height - second.front().box.height + 24 * scale) < 0.001f,
            "T1 height velocity uses the 167 ms capture interval");

    config.detection_result_latency_ms = 0;
    tracker.set_config(config);
    const auto current = tracker.update_at({centered_detection(540, 341, 168, 395)}, 3467 * ms, 3467 * ms);
    require(current.size() == 1 && current.front().id == id, "T1 the current result still matches the stale track");
    const auto after = tracker.predict(3667 * ms);
    require(after.size() == 1 && after.front().id == id && after.front().box.finite() &&
                after.front().box.height > 350 && std::abs(box_center_x(after.front().box) - 540) < 30,
            "T1 the prediction stays on the presenter without collapsing");
}

bool same_box(const Rect& a, const Rect& b) {
    return std::memcmp(&a.x, &b.x, sizeof(float)) == 0 && std::memcmp(&a.y, &b.y, sizeof(float)) == 0 &&
           std::memcmp(&a.width, &b.width, sizeof(float)) == 0 && std::memcmp(&a.height, &b.height, sizeof(float)) == 0;
}

void long_capture_gap_clears_velocity() {
    constexpr uint64_t ms = 1000000;
    ByteTrackTracker tracker(test_config());
    const auto first = tracker.update_at({centered_detection(500, 350, 180, 420)}, 1000 * ms, 4000 * ms);
    require(first.size() == 1, "T2 initial measurement creates a track");
    const int id = first.front().id;
    const auto moving = tracker.update_at({centered_detection(516, 356, 178, 408)}, 1200 * ms, 4100 * ms);
    require(moving.size() == 1 && moving.front().id == id, "T2 adjacent measurement keeps the track");
    const auto coast = tracker.predict(4150 * ms);
    require(coast.size() == 1 && box_center_x(coast.front().box) > box_center_x(moving.front().box),
            "T2 the track is moving before the capture gap");
    const auto after = tracker.update_at({centered_detection(545, 365, 151, 370)}, 3500 * ms, 4200 * ms);
    require(after.size() == 1 && after.front().id == id, "T2 measurement after a 2.3 s capture gap matches");
    const auto predicted = tracker.predict(4400 * ms);
    require(predicted.size() == 1 && predicted.front().id == id && same_box(predicted.front().box, after.front().box),
            "T2 neither prior velocity nor the long-gap residual moves the predicted box");
}

void extreme_size_change_stays_in_prediction_band() {
    constexpr uint64_t ms = 1000000;
    for (bool shrink : {false, true}) {
        const float first_width = shrink ? 200.0f : 130.0f;
        const float first_height = shrink ? 400.0f : 240.0f;
        const float width = shrink ? 100.0f : 310.0f;
        const float height = shrink ? 240.0f : 400.0f;
        const float aspect = width / height;
        ByteTrackTracker tracker(test_config());
        const auto first =
            tracker.update_at({centered_detection(500, 350, first_width, first_height)}, 1000 * ms, 1000 * ms);
        require(first.size() == 1, "T3 first measurement creates a track");
        const auto resized = tracker.update_at({centered_detection(500, 350, width, height)}, 1005 * ms, 1005 * ms);
        require(resized.size() == 1 && resized.front().id == first.front().id,
                "T3 the extreme size change matches the track");
        const auto predicted = tracker.predict(1155 * ms);
        require(predicted.size() == 1 && predicted.front().id == first.front().id, "T3 prediction keeps the track");
        const Rect& box = predicted.front().box;
        const float predicted_aspect = box.width / box.height;
        require(box.height >= height / 2 && box.height <= height * 2, "T3 predicted height stays within a factor of 2");
        require(predicted_aspect >= aspect / 2 - 0.000001f && predicted_aspect <= aspect * 2 + 0.000001f,
                "T3 predicted aspect stays within a factor of 2");
    }
}

void low_confidence_size_check_covers_all_passes() {
    struct Pass {
        const char* name;
        float confidence;
        bool locked;
        size_t TrackerDiagnostics::* specific_updates;
    };
    const Pass passes[] = {
        {"second", 0.30f, false, nullptr},
        {"active-low", 0.09f, false, &TrackerDiagnostics::active_low_confidence_matched_updates},
        {"locked-low", 0.06f, true, &TrackerDiagnostics::locked_low_confidence_matched_updates},
    };
    constexpr uint64_t ms = 1000000;
    for (const Pass& pass : passes) {
        for (float bad_height : {220.0f, 1000.0f}) {
            auto config = test_config();
            config.track_high_thresh = 0.45f;
            ByteTrackTracker tracker(config);
            const auto first = tracker.update({centered_detection(500, 350, 180, 480)}, 1000 * ms);
            require(first.size() == 1, "T4 first measurement creates a track");
            const int id = first.front().id;
            TrackerUpdateOptions options;
            if (pass.locked) {
                options.allow_new_tracks = false;
                options.locked_track_ids = {id};
            }
            const std::string label = std::string("T4 ") + pass.name;
            const auto bad = centered_detection(500, 350, 180, bad_height, pass.confidence);
            tracker.update({bad}, 1020 * ms, options);
            require(tracker.diagnostics().low_confidence_matched_updates == 0 &&
                        debug_track_by_id(tracker, id).last_seen_ns == 1000 * ms,
                    label + " rejects a centred detection outside the measured height band");
            const auto good = centered_detection(545, 350, 180, 250, pass.confidence);
            const auto matched = tracker.update({bad, good}, 1040 * ms, options);
            require(matched.size() == 1 && matched.front().id == id && matched.front().low_confidence_update &&
                        matched.front().last_seen_ns == 1040 * ms &&
                        tracker.diagnostics().low_confidence_matched_updates == 1,
                    label + " accepts the in-band candidate despite the competing out-of-band candidate");
            if (pass.specific_updates != nullptr)
                require(tracker.diagnostics().*pass.specific_updates == 1, label + " exercised its intended pass");
        }
    }
}

bool same_track(const PersonTrack& a, const PersonTrack& b) {
    return same_box(a.box, b.box) && std::memcmp(&a.confidence, &b.confidence, sizeof(float)) == 0 && a.id == b.id &&
           a.last_seen_ns == b.last_seen_ns && a.missed_frames == b.missed_frames &&
           a.occlusion_hold == b.occlusion_hold && a.occlusion_hold_age_ms == b.occlusion_hold_age_ms &&
           a.low_confidence_update == b.low_confidence_update && a.state == b.state;
}

void update_matches_update_at_equal_times() {
    ByteTrackTracker legacy(test_config());
    ByteTrackTracker explicit_time(test_config());
    std::mt19937 random(1802);
    uint64_t now = 1000000000;
    for (int i = 0; i < 450; ++i) {
        now += i % 97 == 0 ? 2400000000ULL : (20 + random() % 150) * 1000000ULL;
        std::vector<Detection> detections;
        for (float subject : {420.0f, 800.0f}) {
            if (random() % 5 == 0)
                continue;
            const float x = subject + static_cast<float>(random() % 72);
            const float height = 290 + static_cast<float>(random() % 181);
            const float confidence = static_cast<float>(6 + random() % 91) / 100;
            detections.push_back(centered_detection(x, 425, height * 0.38f, height, confidence));
        }
        const bool predict = i % 5 == 0;
        const auto a = predict ? legacy.predict(now) : legacy.update(detections, now);
        const auto b = predict ? explicit_time.predict(now) : explicit_time.update_at(detections, now, now);
        const auto debug_a = legacy.debug_tracks(), debug_b = explicit_time.debug_tracks();
        require(std::equal(a.begin(), a.end(), b.begin(), b.end(), same_track) &&
                    std::equal(debug_a.begin(), debug_a.end(), debug_b.begin(), debug_b.end(), same_track),
                "T5 the legacy update and equal-time update_at produce identical tracks");
    }
}

void duplicate_detection_does_not_create_a_second_track() {
    constexpr uint64_t ms = 1000000;
    ByteTrackTracker tracker;
    const auto person = centered_detection(300, 300, 100, 200);
    const auto duplicate = centered_detection(311, 300, 100, 200);
    const auto first = tracker.update({person}, 1000 * ms);
    require(first.size() == 1, "P18-03 T1 the initial detection creates a track");

    const auto next = tracker.update({person, duplicate}, 1033 * ms);
    require(next.size() == 1 && next.front().id == first.front().id && tracker.debug_tracks().size() == 1,
            "P18-03 T1 a duplicate of the matched detection creates no track");
}

void overlapping_detections_only_start_distinct_tracks() {
    constexpr uint64_t ms = 1000000;
    const auto person = centered_detection(300, 300, 100, 200);
    const auto duplicate = centered_detection(311, 300, 100, 200);
    ByteTrackTracker one_person;
    require(one_person.update({person, duplicate}, 1000 * ms).size() == 1 && one_person.debug_tracks().size() == 1,
            "P18-03 T2 a duplicate at birth creates no second track");

    const auto other_person = centered_detection(340, 300, 100, 200);
    ByteTrackTracker two_people;
    require(two_people.update({person, other_person}, 1000 * ms).size() == 2,
            "P18-03 T2 detections with IoU below 0.45 each start a track");
}

void pause_recovery_requires_a_capture_gap() {
    constexpr uint64_t ms = 1000000;
    const auto person = centered_detection(300, 300, 100, 200);
    const auto moved = centered_detection(365, 300, 100, 200);
    for (const uint64_t gap_ms : {600, 400}) {
        ByteTrackTracker tracker;
        const auto first = tracker.update_at({person}, 1000 * ms, 1000 * ms);
        require(first.size() == 1, "P18-03 T3 the initial detection creates a track");
        const int id = first.front().id;
        const auto next = tracker.update_at({moved}, (1000 + gap_ms) * ms, (1000 + gap_ms) * ms);
        if (gap_ms == 600) {
            require(next.size() == 1 && next.front().id == id && next.front().last_seen_ns == 1600 * ms,
                    "P18-03 T3 a 600 ms capture gap allows the original track to take the moved detection");
        } else {
            require(std::any_of(
                        next.begin(), next.end(),
                        [id](const PersonTrack& track) { return track.id != id && track.state == TrackState::New; }) &&
                        debug_track_by_id(tracker, id).last_seen_ns == 1000 * ms,
                    "P18-03 T3 a 400 ms capture gap leaves the original track unmatched and starts a new track");
        }
    }
}

void pause_recovery_keeps_the_locked_track_after_a_stale_burst() {
    constexpr uint64_t ms = 1000000;
    ByteTrackTracker tracker;
    const auto person = centered_detection(300, 300, 100, 200);
    const auto first = tracker.update_at({person}, 1000 * ms, 3034 * ms);
    require(first.size() == 1, "P18-03 T4 the first delayed result creates a track");
    const int id = first.front().id;

    TrackerUpdateOptions options;
    options.allow_new_tracks = false;
    options.locked_track_ids = {id};
    const auto second = tracker.update_at({person}, 1033 * ms, 3067 * ms, options);
    require(second.size() == 1 && second.front().id == id && second.front().last_seen_ns == 3067 * ms,
            "P18-03 T4 the second delayed result updates the locked track");

    const auto moved = centered_detection(365, 300, 100, 200);
    const auto next = tracker.update_at({moved}, 3066 * ms, 3100 * ms, options);
    require(next.size() == 1 && next.front().id == id && next.front().state == TrackState::Tracked &&
                next.front().last_seen_ns == 3100 * ms && !next.front().occlusion_hold &&
                tracker.diagnostics().locked_subject_reacquired,
            "P18-03 T4 the 2033 ms capture gap allows reacquisition across a 33 ms tick gap");
}

void pause_recovery_requires_compatible_height_and_position() {
    constexpr uint64_t ms = 1000000;
    const auto person = centered_detection(300, 300, 40, 100);
    const auto check_no_match = [&](const Detection& candidate, const char* message) {
        ByteTrackTracker tracker;
        const auto first = tracker.update_at({person}, 1000 * ms, 1000 * ms);
        require(first.size() == 1, "P18-03 T5 the initial detection creates a track");
        const int id = first.front().id;
        const auto next = tracker.update_at({candidate}, 1600 * ms, 1600 * ms);
        require(
            std::any_of(next.begin(), next.end(),
                        [id](const PersonTrack& track) { return track.id != id && track.state == TrackState::New; }) &&
                debug_track_by_id(tracker, id).last_seen_ns == 1000 * ms,
            message);
    };

    check_no_match(centered_detection(350, 300, 40, 160), "P18-03 T5 the pause pass rejects a height ratio of 1.6");
    check_no_match(centered_detection(360, 300, 40, 100),
                   "P18-03 T5 the pause pass rejects a centre distance of 0.6 times the larger height");
}

void pause_recovery_requires_high_confidence() {
    constexpr uint64_t ms = 1000000;
    ByteTrackTracker tracker;
    const auto person = centered_detection(300, 300, 100, 200);
    const auto first = tracker.update_at({person}, 1000 * ms, 1000 * ms);
    require(first.size() == 1, "P18-03 T6 the initial detection creates a track");
    const int id = first.front().id;
    const auto moved = centered_detection(365, 300, 100, 200, 0.30f);
    tracker.update_at({moved}, 1600 * ms, 1600 * ms);
    require(tracker.debug_tracks().size() == 1 && debug_track_by_id(tracker, id).last_seen_ns == 1000 * ms &&
                tracker.diagnostics().low_confidence_matched_updates == 0,
            "P18-03 T6 a low-confidence candidate inside the pause gate does not update the track");
}

} // namespace

int main() {
    try {
        invalid_confidence_never_creates_tracks();
        stable_id_across_moving_detections();
        low_confidence_recovery_keeps_same_id();
        lost_track_is_removed_after_buffer();
        active_track_low_confidence_does_not_create_new_tracks();
        candidate_floor_accepts_low_candidates_without_new_ids();
        active_track_low_confidence_can_update_existing_track();
        far_low_confidence_candidate_does_not_hijack_track();
        locked_track_low_confidence_is_more_tolerant_than_normal_matching();
        new_person_gets_new_id();
        two_person_near_crossing_smoke();
        locked_track_blocks_new_subjects();
        predict_keeps_active_track_without_incrementing_missed_frames();
        stale_prediction_guard_holds_track_without_marking_lost();
        update_with_no_detections_enters_occlusion_hold_after_prediction();
        occlusion_hold_releases_subject_after_timeout();
        subject_lock_filters_predicted_tracks();
        iou_predict_returns_active_tracks_and_respects_lock_options();
        tracker_boundaries_reject_malformed_detections();
        stale_burst_uses_capture_interval();
        long_capture_gap_clears_velocity();
        extreme_size_change_stays_in_prediction_band();
        low_confidence_size_check_covers_all_passes();
        update_matches_update_at_equal_times();
        duplicate_detection_does_not_create_a_second_track();
        overlapping_detections_only_start_distinct_tracks();
        pause_recovery_requires_a_capture_gap();
        pause_recovery_keeps_the_locked_track_after_a_stale_burst();
        pause_recovery_requires_compatible_height_and_position();
        pause_recovery_requires_high_confidence();
    } catch (const std::exception& error) {
        std::cerr << "bytetrack_tracker_tests failed: " << error.what() << '\n';
        return 1;
    }

    std::cout << "bytetrack_tracker_tests passed\n";
    return 0;
}
