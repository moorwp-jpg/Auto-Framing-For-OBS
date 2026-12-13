#include "tracker/bytetrack_tracker.hpp"

#include "tracker/assignment.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

namespace autoframing {
namespace {

constexpr float minimum_aspect = 0.05f;
constexpr float minimum_height = 1.0f;
constexpr double nanoseconds_per_second = 1000000000.0;
constexpr double nominal_motion_step_seconds = 1.0 / 30.0;
constexpr double minimum_velocity_interval_seconds = 0.001;
constexpr double maximum_velocity_interval_seconds = 2.0;
constexpr double maximum_prediction_step_seconds = 0.25;
// A predicted box keeps its height and aspect within this factor of the last measurement.
constexpr float prediction_size_band = 2.0f;
// A low-confidence detection may update a track only within this height factor of its last measurement.
constexpr float low_confidence_size_ratio = 2.0f;
// A track whose last measurement was captured at least this long before the current result may be reacquired by
// position and size: IoU at least pause_recovery_iou, or a centre distance of at most pause_recovery_proximity of the
// larger height, with a height within pause_recovery_size_ratio of its last measurement.
constexpr uint32_t pause_recovery_ms = 500;
constexpr float pause_recovery_iou = 0.10f;
constexpr float pause_recovery_proximity = 0.55f;
constexpr float pause_recovery_size_ratio = 1.5f;
// A detection that overlaps a detection already used by a track in the same call by more than this IoU is treated
// as a duplicate and starts no track.
constexpr float duplicate_detection_iou = 0.5f;

struct BoxMeasurement {
    float center_x = 0.0f;
    float center_y = 0.0f;
    float aspect = 1.0f;
    float height = 0.0f;
};

float finite_or(float value, float fallback) { return std::isfinite(value) ? value : fallback; }

float clamp_threshold(float value, float minimum, float maximum) {
    return std::clamp(finite_or(value, minimum), minimum, maximum);
}

BoxMeasurement measurement_from_rect(const Rect& box) {
    if (!box.valid()) {
        return {};
    }

    return {
        box.center_x(),
        box.center_y(),
        std::max(minimum_aspect, box.width / std::max(minimum_height, box.height)),
        std::max(minimum_height, box.height),
    };
}

bool is_active_state(TrackState state) { return state == TrackState::New || state == TrackState::Tracked; }

bool is_matchable_state(TrackState state) {
    return state == TrackState::New || state == TrackState::Tracked || state == TrackState::Lost;
}

bool is_active_track(const PersonTrack& track) {
    return is_active_state(track.state) && (track.missed_frames == 0 || track.occlusion_hold);
}

bool track_is_locked_or_unlocked(const PersonTrack& track, const TrackerUpdateOptions& options) {
    return options.locked_track_ids.empty() ||
           std::find(options.locked_track_ids.begin(), options.locked_track_ids.end(), track.id) !=
               options.locked_track_ids.end();
}

bool track_is_explicitly_locked(const PersonTrack& track, const TrackerUpdateOptions& options) {
    return !options.locked_track_ids.empty() &&
           std::find(options.locked_track_ids.begin(), options.locked_track_ids.end(), track.id) !=
               options.locked_track_ids.end();
}

uint32_t elapsed_milliseconds(uint64_t previous_timestamp_ns, uint64_t current_timestamp_ns) {
    if (previous_timestamp_ns == 0 || current_timestamp_ns <= previous_timestamp_ns) {
        return 0;
    }

    const uint64_t elapsed_ns = current_timestamp_ns - previous_timestamp_ns;
    return static_cast<uint32_t>(std::min<uint64_t>(elapsed_ns / 1000000ULL, std::numeric_limits<uint32_t>::max()));
}

uint32_t hold_ms_for_track(const PersonTrack& track, const TrackerUpdateOptions& options,
                           const ByteTrackConfig& config) {
    return track_is_explicitly_locked(track, options) ? config.locked_occlusion_hold_ms : config.occlusion_hold_ms;
}

float center_distance_ratio(const Rect& track_box, const Rect& detection_box) {
    if (!track_box.valid() || !detection_box.valid()) {
        return std::numeric_limits<float>::max();
    }

    const float dx = track_box.center_x() - detection_box.center_x();
    const float dy = track_box.center_y() - detection_box.center_y();
    const float distance = std::sqrt(dx * dx + dy * dy);
    const float reference = std::max({minimum_height, track_box.height, detection_box.height});
    return distance / reference;
}

using PairGate = std::function<bool(size_t, size_t)>;

// greedy_iou_match with a per-pair gate applied before ranking.
std::vector<AssignmentMatch> gated_iou_match(const std::vector<Rect>& track_boxes,
                                             const std::vector<Rect>& detection_boxes, float iou_threshold,
                                             const PairGate& allowed) {
    struct CandidateMatch {
        size_t track_index = 0;
        size_t detection_index = 0;
        float iou = 0.0f;
    };
    std::vector<CandidateMatch> candidates;
    for (size_t track_index = 0; track_index < track_boxes.size(); ++track_index) {
        if (!track_boxes[track_index].valid())
            continue;
        for (size_t detection_index = 0; detection_index < detection_boxes.size(); ++detection_index) {
            if (!detection_boxes[detection_index].valid())
                continue;
            const float iou = intersection_over_union(track_boxes[track_index], detection_boxes[detection_index]);
            if (iou >= iou_threshold && allowed(track_index, detection_index))
                candidates.push_back({track_index, detection_index, iou});
        }
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const CandidateMatch& a, const CandidateMatch& b) { return a.iou > b.iou; });
    std::vector<bool> matched_tracks(track_boxes.size(), false);
    std::vector<bool> matched_detections(detection_boxes.size(), false);
    std::vector<AssignmentMatch> matches;
    for (const CandidateMatch& candidate : candidates) {
        if (matched_tracks[candidate.track_index] || matched_detections[candidate.detection_index])
            continue;
        matched_tracks[candidate.track_index] = true;
        matched_detections[candidate.detection_index] = true;
        matches.push_back({candidate.track_index, candidate.detection_index, candidate.iou});
    }
    return matches;
}

std::vector<AssignmentMatch> greedy_spatial_match(const std::vector<Rect>& track_boxes,
                                                  const std::vector<Rect>& detection_boxes, float iou_threshold,
                                                  float proximity_threshold, const PairGate& allowed) {
    struct CandidateMatch {
        size_t track_index = 0;
        size_t detection_index = 0;
        float score = 0.0f;
    };

    std::vector<CandidateMatch> candidates;
    candidates.reserve(track_boxes.size() * detection_boxes.size());

    for (size_t track_index = 0; track_index < track_boxes.size(); ++track_index) {
        if (!track_boxes[track_index].valid()) {
            continue;
        }

        for (size_t detection_index = 0; detection_index < detection_boxes.size(); ++detection_index) {
            if (!detection_boxes[detection_index].valid()) {
                continue;
            }

            const float iou = intersection_over_union(track_boxes[track_index], detection_boxes[detection_index]);
            const float proximity = center_distance_ratio(track_boxes[track_index], detection_boxes[detection_index]);
            if (iou < iou_threshold && proximity > proximity_threshold) {
                continue;
            }
            if (!allowed(track_index, detection_index)) {
                continue;
            }

            const float proximity_score = std::max(0.0f, 1.0f - proximity);
            candidates.push_back({track_index, detection_index, std::max(iou, proximity_score * 0.5f)});
        }
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const CandidateMatch& a, const CandidateMatch& b) { return a.score > b.score; });

    std::vector<bool> matched_tracks(track_boxes.size(), false);
    std::vector<bool> matched_detections(detection_boxes.size(), false);
    std::vector<AssignmentMatch> matches;

    for (const CandidateMatch& candidate : candidates) {
        if (matched_tracks[candidate.track_index] || matched_detections[candidate.detection_index]) {
            continue;
        }

        matched_tracks[candidate.track_index] = true;
        matched_detections[candidate.detection_index] = true;
        matches.push_back({candidate.track_index, candidate.detection_index, candidate.score});
    }

    return matches;
}

ByteTrackConfig sanitize_config(ByteTrackConfig config) {
    config.detector_candidate_floor = clamp_threshold(config.detector_candidate_floor, 0.01f, 0.50f);
    config.track_high_thresh = clamp_threshold(config.track_high_thresh, 0.01f, 0.99f);
    config.track_low_thresh = clamp_threshold(config.track_low_thresh, 0.01f, config.track_high_thresh);
    config.new_track_thresh = clamp_threshold(config.new_track_thresh, 0.01f, 0.99f);
    config.match_thresh = clamp_threshold(config.match_thresh, 0.01f, 0.99f);
    config.track_buffer_frames = std::clamp<uint32_t>(config.track_buffer_frames, 1, 600);
    config.active_track_low_confidence_floor =
        clamp_threshold(config.active_track_low_confidence_floor, 0.01f, config.track_low_thresh);
    config.locked_track_low_confidence_floor =
        clamp_threshold(config.locked_track_low_confidence_floor, 0.01f, config.active_track_low_confidence_floor);
    config.detector_candidate_floor =
        std::min(config.detector_candidate_floor, config.locked_track_low_confidence_floor);
    config.occlusion_hold_ms = std::clamp<uint32_t>(config.occlusion_hold_ms, 100, 5000);
    config.locked_occlusion_hold_ms = std::clamp<uint32_t>(
        std::max(config.locked_occlusion_hold_ms, config.occlusion_hold_ms), config.occlusion_hold_ms, 10000);
    config.occlusion_prediction_decay = clamp_threshold(config.occlusion_prediction_decay, 0.01f, 1.0f);
    config.prediction_drift_guard_ms = std::clamp<uint32_t>(config.prediction_drift_guard_ms, 250, 10000);
    config.prediction_hold_ms = std::clamp<uint32_t>(
        std::max(config.prediction_hold_ms, config.prediction_drift_guard_ms), config.prediction_drift_guard_ms, 20000);
    config.correction_position_gain = clamp_threshold(config.correction_position_gain, 0.05f, 0.95f);
    config.correction_velocity_gain = clamp_threshold(config.correction_velocity_gain, 0.01f, 0.90f);
    config.delayed_correction_position_gain =
        clamp_threshold(config.delayed_correction_position_gain, 0.05f, config.correction_position_gain);
    config.delayed_correction_velocity_gain =
        clamp_threshold(config.delayed_correction_velocity_gain, 0.01f, config.correction_velocity_gain);
    config.delayed_correction_ms = std::clamp<uint32_t>(config.delayed_correction_ms, 50, 5000);
    config.detection_result_latency_ms = std::clamp<uint32_t>(config.detection_result_latency_ms, 0, 5000);
    config.large_residual_ratio = clamp_threshold(config.large_residual_ratio, 0.05f, 2.0f);
    config.recently_lost_recovery_ms = std::clamp<uint32_t>(config.recently_lost_recovery_ms, 250, 5000);
    config.locked_recently_lost_recovery_ms =
        std::clamp<uint32_t>(std::max(config.locked_recently_lost_recovery_ms, config.recently_lost_recovery_ms),
                             config.recently_lost_recovery_ms, 10000);
    return config;
}

double elapsed_seconds(uint64_t previous_timestamp_ns, uint64_t current_timestamp_ns) {
    if (previous_timestamp_ns == 0 || current_timestamp_ns <= previous_timestamp_ns) {
        return 0.0;
    }

    return static_cast<double>(current_timestamp_ns - previous_timestamp_ns) / nanoseconds_per_second;
}

} // namespace

ByteTrackConfig bytetrack_config_for_sensitivity(TrackingSensitivity sensitivity) {
    ByteTrackConfig config;
    switch (sensitivity) {
    case TrackingSensitivity::Conservative:
        config.track_high_thresh = 0.55f;
        config.track_low_thresh = 0.15f;
        config.new_track_thresh = 0.65f;
        config.match_thresh = 0.35f;
        config.track_buffer_frames = 12;
        return config;
    case TrackingSensitivity::Persistent:
        config.track_high_thresh = 0.35f;
        config.track_low_thresh = 0.05f;
        config.new_track_thresh = 0.45f;
        config.match_thresh = 0.25f;
        config.track_buffer_frames = 60;
        return config;
    case TrackingSensitivity::Balanced:
    default:
        return config;
    }
}

ByteTrackConfig bytetrack_config_from_settings(const AutoFramingSettings& settings) {
    ByteTrackConfig config = bytetrack_config_for_sensitivity(settings.tracking_sensitivity);

    if (settings.bytetrack_track_high_thresh > 0.0) {
        config.track_high_thresh = static_cast<float>(settings.bytetrack_track_high_thresh);
    }
    if (settings.bytetrack_track_low_thresh > 0.0) {
        config.track_low_thresh = static_cast<float>(settings.bytetrack_track_low_thresh);
    }
    if (settings.bytetrack_new_track_thresh > 0.0) {
        config.new_track_thresh = static_cast<float>(settings.bytetrack_new_track_thresh);
    }
    if (settings.bytetrack_match_thresh > 0.0) {
        config.match_thresh = static_cast<float>(settings.bytetrack_match_thresh);
    }
    if (settings.bytetrack_track_buffer_frames > 0) {
        config.track_buffer_frames = settings.bytetrack_track_buffer_frames;
    }
    config.prediction_drift_guard_ms = std::max<uint32_t>(750, settings.detection_interval_ms * 2);
    config.prediction_hold_ms =
        std::max<uint32_t>(config.prediction_drift_guard_ms * 2, settings.detection_interval_ms * 4);
    config.delayed_correction_ms = std::max<uint32_t>(220, settings.detection_interval_ms * 2);

    return sanitize_config(config);
}

ByteTrackTracker::ByteTrackTracker(ByteTrackConfig config) : config_(sanitize_config(config)) {}

void ByteTrackTracker::set_config(ByteTrackConfig config) { config_ = sanitize_config(config); }

void ByteTrackTracker::reset() {
    tracks_.clear();
    diagnostics_ = {};
    next_id_ = 1;
}

void ByteTrackTracker::initiate_motion(KalmanBoxFilter& motion, const Rect& box, uint64_t timestamp_ns,
                                       uint64_t capture_ns) {
    const BoxMeasurement measurement = measurement_from_rect(box);
    motion.center_x = measurement.center_x;
    motion.center_y = measurement.center_y;
    motion.aspect = measurement.aspect;
    motion.height = measurement.height;
    motion.velocity_x = 0.0f;
    motion.velocity_y = 0.0f;
    motion.velocity_aspect = 0.0f;
    motion.velocity_height = 0.0f;
    motion.motion_timestamp_ns = timestamp_ns;
    remember_measurement(motion, box, timestamp_ns, capture_ns);
    motion.initialized = true;
}

void ByteTrackTracker::remember_measurement(KalmanBoxFilter& motion, const Rect& box, uint64_t timestamp_ns,
                                            uint64_t capture_ns) {
    const BoxMeasurement measurement = measurement_from_rect(box);
    motion.measurement_center_x = measurement.center_x;
    motion.measurement_center_y = measurement.center_y;
    motion.measurement_aspect = measurement.aspect;
    motion.measurement_height = measurement.height;
    motion.measurement_timestamp_ns = timestamp_ns;
    motion.measurement_capture_ns = capture_ns;
}

Rect ByteTrackTracker::predict_motion(KalmanBoxFilter& motion, uint64_t timestamp_ns, const ByteTrackConfig& config) {
    if (!motion.initialized) {
        return {};
    }

    double step_seconds =
        std::min(elapsed_seconds(motion.motion_timestamp_ns, timestamp_ns), maximum_prediction_step_seconds);
    const double age_since_measurement_seconds = elapsed_seconds(motion.measurement_timestamp_ns, timestamp_ns);
    const double guard_seconds = static_cast<double>(config.prediction_drift_guard_ms) / 1000.0;
    const double hold_seconds = static_cast<double>(config.prediction_hold_ms) / 1000.0;
    float velocity_scale = 1.0f;

    if (age_since_measurement_seconds >= hold_seconds) {
        step_seconds = 0.0;
        motion.velocity_x = 0.0f;
        motion.velocity_y = 0.0f;
        motion.velocity_aspect = 0.0f;
        motion.velocity_height = 0.0f;
    } else if (age_since_measurement_seconds > guard_seconds && hold_seconds > guard_seconds) {
        const double guard_window = hold_seconds - guard_seconds;
        const double guarded_age = age_since_measurement_seconds - guard_seconds;
        velocity_scale = static_cast<float>(std::clamp(1.0 - guarded_age / guard_window, 0.0, 1.0));
        motion.velocity_x *= velocity_scale;
        motion.velocity_y *= velocity_scale;
        motion.velocity_aspect *= velocity_scale;
        motion.velocity_height *= velocity_scale;
    }

    constexpr double occlusion_decay_start_seconds = 0.5;
    if (step_seconds > 0.0 && age_since_measurement_seconds > occlusion_decay_start_seconds) {
        const float decay = static_cast<float>(std::pow(config.occlusion_prediction_decay, step_seconds));
        motion.velocity_x *= decay;
        motion.velocity_y *= decay;
        motion.velocity_aspect *= decay;
        motion.velocity_height *= decay;
    }

    if (step_seconds > 0.0) {
        motion.center_x += motion.velocity_x * static_cast<float>(step_seconds);
        motion.center_y += motion.velocity_y * static_cast<float>(step_seconds);
        motion.aspect =
            std::max(minimum_aspect, motion.aspect + motion.velocity_aspect * static_cast<float>(step_seconds));
        motion.height =
            std::max(minimum_height, motion.height + motion.velocity_height * static_cast<float>(step_seconds));
        motion.height =
            std::clamp(motion.height, std::max(minimum_height, motion.measurement_height / prediction_size_band),
                       std::max(minimum_height, motion.measurement_height * prediction_size_band));
        motion.aspect =
            std::clamp(motion.aspect, std::max(minimum_aspect, motion.measurement_aspect / prediction_size_band),
                       std::max(minimum_aspect, motion.measurement_aspect * prediction_size_band));
    }
    if (timestamp_ns > motion.motion_timestamp_ns) {
        motion.motion_timestamp_ns = timestamp_ns;
    }

    const float height = std::max(minimum_height, motion.height);
    const float width = std::max(minimum_height, motion.aspect * height);
    return make_centered_rect(motion.center_x, motion.center_y, width, height);
}

Rect ByteTrackTracker::update_motion(KalmanBoxFilter& motion, const Rect& box, uint64_t timestamp_ns,
                                     uint64_t capture_ns, const ByteTrackConfig& config) {
    if (!motion.initialized) {
        initiate_motion(motion, box, timestamp_ns, capture_ns);
        return box;
    }

    const BoxMeasurement measurement = measurement_from_rect(box);
    const float residual_x = measurement.center_x - motion.center_x;
    const float residual_y = measurement.center_y - motion.center_y;
    const float residual_aspect = measurement.aspect - motion.aspect;
    const float residual_height = measurement.height - motion.height;
    const double measurement_interval_seconds = elapsed_seconds(motion.measurement_timestamp_ns, timestamp_ns);
    const float residual_distance = std::sqrt(residual_x * residual_x + residual_y * residual_y);
    const float residual_reference = std::max(minimum_height, motion.height);

    float position_gain = config.correction_position_gain;
    float velocity_gain = config.correction_velocity_gain;
    constexpr float velocity_decay = 0.50f;
    if (measurement_interval_seconds * 1000.0 > static_cast<double>(config.delayed_correction_ms) ||
        config.detection_result_latency_ms > config.delayed_correction_ms ||
        residual_distance > residual_reference * config.large_residual_ratio) {
        position_gain = config.delayed_correction_position_gain;
        velocity_gain = config.delayed_correction_velocity_gain;
    }

    motion.center_x += residual_x * position_gain;
    motion.center_y += residual_y * position_gain;
    motion.aspect = std::max(minimum_aspect, motion.aspect + residual_aspect * position_gain);
    motion.height = std::max(minimum_height, motion.height + residual_height * position_gain);

    // Velocity uses the time between the frames the measurements came from, not when they were consumed.
    double velocity_interval_seconds = elapsed_seconds(motion.measurement_capture_ns, capture_ns);
    const bool velocity_gap = velocity_interval_seconds > maximum_velocity_interval_seconds;
    if (velocity_interval_seconds < minimum_velocity_interval_seconds || velocity_gap) {
        velocity_interval_seconds = nominal_motion_step_seconds;
    }

    motion.velocity_x = motion.velocity_x * velocity_decay + ((measurement.center_x - motion.measurement_center_x) /
                                                              static_cast<float>(velocity_interval_seconds)) *
                                                                 velocity_gain;
    motion.velocity_y = motion.velocity_y * velocity_decay + ((measurement.center_y - motion.measurement_center_y) /
                                                              static_cast<float>(velocity_interval_seconds)) *
                                                                 velocity_gain;
    motion.velocity_aspect =
        motion.velocity_aspect * velocity_decay +
        ((measurement.aspect - motion.measurement_aspect) / static_cast<float>(velocity_interval_seconds)) *
            velocity_gain;
    motion.velocity_height =
        motion.velocity_height * velocity_decay +
        ((measurement.height - motion.measurement_height) / static_cast<float>(velocity_interval_seconds)) *
            velocity_gain;

    // Across a longer gap the measurements say nothing about current velocity.
    if (velocity_gap) {
        motion.velocity_x = 0.0f;
        motion.velocity_y = 0.0f;
        motion.velocity_aspect = 0.0f;
        motion.velocity_height = 0.0f;
    }

    if (timestamp_ns > motion.motion_timestamp_ns) {
        motion.motion_timestamp_ns = timestamp_ns;
    }
    remember_measurement(motion, box, timestamp_ns, capture_ns);

    const float height = std::max(minimum_height, motion.height);
    const float width = std::max(minimum_height, motion.aspect * height);
    return make_centered_rect(motion.center_x, motion.center_y, width, height);
}

void ByteTrackTracker::update_track_from_detection(InternalTrack& track, const Detection& detection,
                                                   uint64_t timestamp_ns, uint64_t capture_ns, TrackState state,
                                                   const ByteTrackConfig& config, bool low_confidence_update) {
    track.person.box = update_motion(track.motion, detection.box, timestamp_ns, capture_ns, config);
    track.person.confidence = detection.confidence;
    track.person.last_seen_ns = timestamp_ns;
    track.person.missed_frames = 0;
    track.person.occlusion_hold = false;
    track.person.occlusion_hold_age_ms = 0;
    track.person.low_confidence_update = low_confidence_update;
    track.person.state = state;
}

std::vector<PersonTrack> ByteTrackTracker::update(const std::vector<Detection>& detections, uint64_t timestamp_ns,
                                                  const TrackerUpdateOptions& options) {
    return update_at(detections, timestamp_ns, timestamp_ns, options);
}

std::vector<PersonTrack> ByteTrackTracker::update_at(const std::vector<Detection>& detections, uint64_t capture_ns,
                                                     uint64_t timestamp_ns, const TrackerUpdateOptions& options) {
    const auto low_confidence_size_matches = [&](size_t track_index, size_t detection_index) {
        const float ratio = detections[detection_index].box.height /
                            std::max(minimum_height, tracks_[track_index].motion.measurement_height);
        return ratio >= 1.0f / low_confidence_size_ratio && ratio <= low_confidence_size_ratio;
    };
    diagnostics_.low_confidence_matched_updates = 0;
    diagnostics_.active_low_confidence_matched_updates = 0;
    diagnostics_.locked_low_confidence_matched_updates = 0;
    diagnostics_.low_confidence_candidates = 0;
    diagnostics_.occlusion_hold_active = false;
    diagnostics_.occlusion_hold_age_ms = 0;
    diagnostics_.locked_subject_reacquired = false;
    diagnostics_.recently_lost_track_recovery_active = false;

    for (InternalTrack& track : tracks_) {
        if (track.person.state == TrackState::Removed) {
            continue;
        }

        const Rect predicted = predict_motion(track.motion, timestamp_ns, config_);
        if (predicted.valid()) {
            track.person.box = predicted;
        }
        if (track.person.missed_frames < std::numeric_limits<uint32_t>::max()) {
            ++track.person.missed_frames;
        }
        track.person.low_confidence_update = false;
    }

    std::vector<size_t> high_detection_indices;
    std::vector<size_t> low_detection_indices;
    std::vector<size_t> active_low_detection_indices;
    std::vector<size_t> locked_low_detection_indices;
    high_detection_indices.reserve(detections.size());
    low_detection_indices.reserve(detections.size());
    active_low_detection_indices.reserve(detections.size());
    locked_low_detection_indices.reserve(detections.size());

    for (size_t i = 0; i < detections.size(); ++i) {
        if (!valid_detection(detections[i]) || detections[i].confidence < config_.detector_candidate_floor) {
            continue;
        }

        if (detections[i].confidence < config_.track_high_thresh)
            ++diagnostics_.low_confidence_candidates;

        if (detections[i].confidence >= config_.track_high_thresh) {
            high_detection_indices.push_back(i);
        } else if (detections[i].confidence >= config_.track_low_thresh) {
            low_detection_indices.push_back(i);
        } else if (detections[i].confidence >= config_.active_track_low_confidence_floor) {
            active_low_detection_indices.push_back(i);
        } else {
            locked_low_detection_indices.push_back(i);
        }
    }

    std::vector<size_t> first_track_indices;
    std::vector<Rect> first_track_boxes;
    first_track_indices.reserve(tracks_.size());
    first_track_boxes.reserve(tracks_.size());

    for (size_t i = 0; i < tracks_.size(); ++i) {
        const uint32_t recovery_age_ms = elapsed_milliseconds(tracks_[i].motion.measurement_timestamp_ns, timestamp_ns);
        const uint32_t recovery_window_ms = track_is_explicitly_locked(tracks_[i].person, options)
                                                ? config_.locked_recently_lost_recovery_ms
                                                : config_.recently_lost_recovery_ms;
        const bool recoverable_lost =
            tracks_[i].person.state == TrackState::Lost && recovery_age_ms <= recovery_window_ms;
        if (recoverable_lost)
            diagnostics_.recently_lost_track_recovery_active = true;
        if (track_is_locked_or_unlocked(tracks_[i].person, options) &&
            (is_active_state(tracks_[i].person.state) || recoverable_lost)) {
            first_track_indices.push_back(i);
            first_track_boxes.push_back(tracks_[i].person.box);
        }
    }

    std::vector<Rect> high_detection_boxes;
    high_detection_boxes.reserve(high_detection_indices.size());
    for (const size_t detection_index : high_detection_indices) {
        high_detection_boxes.push_back(detections[detection_index].box);
    }

    std::vector<bool> track_matched(tracks_.size(), false);
    std::vector<bool> high_detection_matched(high_detection_indices.size(), false);
    std::vector<bool> detection_used(detections.size(), false);

    for (const AssignmentMatch& match :
         greedy_iou_match(first_track_boxes, high_detection_boxes, config_.match_thresh)) {
        const size_t track_index = first_track_indices[match.track_index];
        const size_t high_index = match.detection_index;
        const size_t detection_index = high_detection_indices[high_index];
        const bool reacquired = tracks_[track_index].person.missed_frames > 0 ||
                                tracks_[track_index].person.occlusion_hold ||
                                tracks_[track_index].person.state == TrackState::Lost;
        if (reacquired && track_is_explicitly_locked(tracks_[track_index].person, options)) {
            diagnostics_.locked_subject_reacquired = true;
        }
        update_track_from_detection(tracks_[track_index], detections[detection_index], timestamp_ns, capture_ns,
                                    TrackState::Tracked, config_);
        track_matched[track_index] = true;
        high_detection_matched[high_index] = true;
        detection_used[detection_index] = true;
    }

    // After a detection pause a track's box may no longer overlap the person enough for IoU matching, so a track whose
    // last measurement is old enough may take an unmatched high-confidence detection by position and size.
    std::vector<size_t> pause_track_indices;
    std::vector<Rect> pause_track_boxes;
    for (const size_t track_index : first_track_indices) {
        if (!track_matched[track_index] &&
            elapsed_milliseconds(tracks_[track_index].motion.measurement_capture_ns, capture_ns) >= pause_recovery_ms) {
            pause_track_indices.push_back(track_index);
            pause_track_boxes.push_back(tracks_[track_index].person.box);
        }
    }

    std::vector<size_t> pause_high_indices;
    std::vector<Rect> pause_detection_boxes;
    for (size_t high_index = 0; high_index < high_detection_indices.size(); ++high_index) {
        if (!high_detection_matched[high_index]) {
            pause_high_indices.push_back(high_index);
            pause_detection_boxes.push_back(detections[high_detection_indices[high_index]].box);
        }
    }

    for (const AssignmentMatch& match : greedy_spatial_match(
             pause_track_boxes, pause_detection_boxes, pause_recovery_iou, pause_recovery_proximity,
             [&](size_t t, size_t d) {
                 const float ratio =
                     detections[high_detection_indices[pause_high_indices[d]]].box.height /
                     std::max(minimum_height, tracks_[pause_track_indices[t]].motion.measurement_height);
                 return ratio >= 1.0f / pause_recovery_size_ratio && ratio <= pause_recovery_size_ratio;
             })) {
        const size_t track_index = pause_track_indices[match.track_index];
        const size_t high_index = pause_high_indices[match.detection_index];
        const size_t detection_index = high_detection_indices[high_index];
        if (track_is_explicitly_locked(tracks_[track_index].person, options)) {
            diagnostics_.locked_subject_reacquired = true;
        }
        update_track_from_detection(tracks_[track_index], detections[detection_index], timestamp_ns, capture_ns,
                                    TrackState::Tracked, config_);
        track_matched[track_index] = true;
        high_detection_matched[high_index] = true;
        detection_used[detection_index] = true;
    }

    std::vector<size_t> second_track_indices;
    std::vector<Rect> second_track_boxes;
    second_track_indices.reserve(tracks_.size());
    second_track_boxes.reserve(tracks_.size());

    for (size_t i = 0; i < tracks_.size(); ++i) {
        if (!track_matched[i] && track_is_locked_or_unlocked(tracks_[i].person, options) &&
            is_active_state(tracks_[i].person.state)) {
            second_track_indices.push_back(i);
            second_track_boxes.push_back(tracks_[i].person.box);
        }
    }

    std::vector<Rect> low_detection_boxes;
    low_detection_boxes.reserve(low_detection_indices.size());
    for (const size_t detection_index : low_detection_indices) {
        low_detection_boxes.push_back(detections[detection_index].box);
    }

    for (const AssignmentMatch& match :
         gated_iou_match(second_track_boxes, low_detection_boxes, config_.match_thresh, [&](size_t t, size_t d) {
             return low_confidence_size_matches(second_track_indices[t], low_detection_indices[d]);
         })) {
        const size_t track_index = second_track_indices[match.track_index];
        const size_t detection_index = low_detection_indices[match.detection_index];
        const bool reacquired =
            tracks_[track_index].person.missed_frames > 0 || tracks_[track_index].person.occlusion_hold;
        if (reacquired && track_is_explicitly_locked(tracks_[track_index].person, options)) {
            diagnostics_.locked_subject_reacquired = true;
        }
        update_track_from_detection(tracks_[track_index], detections[detection_index], timestamp_ns, capture_ns,
                                    TrackState::Tracked, config_, true);
        track_matched[track_index] = true;
        detection_used[detection_index] = true;
        ++diagnostics_.low_confidence_matched_updates;
        ++diagnostics_.active_low_confidence_matched_updates;
    }

    std::vector<size_t> active_low_track_indices;
    std::vector<Rect> active_low_track_boxes;
    active_low_track_indices.reserve(tracks_.size());
    active_low_track_boxes.reserve(tracks_.size());

    for (size_t i = 0; i < tracks_.size(); ++i) {
        if (!track_matched[i] && track_is_locked_or_unlocked(tracks_[i].person, options) &&
            is_active_state(tracks_[i].person.state)) {
            active_low_track_indices.push_back(i);
            active_low_track_boxes.push_back(tracks_[i].person.box);
        }
    }

    std::vector<Rect> active_low_detection_boxes;
    active_low_detection_boxes.reserve(active_low_detection_indices.size());
    for (const size_t detection_index : active_low_detection_indices) {
        active_low_detection_boxes.push_back(detections[detection_index].box);
    }

    const float active_low_iou_threshold = std::max(0.12f, config_.match_thresh * 0.65f);
    for (const AssignmentMatch& match : greedy_spatial_match(
             active_low_track_boxes, active_low_detection_boxes, active_low_iou_threshold, 0.55f,
             [&](size_t t, size_t d) {
                 return low_confidence_size_matches(active_low_track_indices[t], active_low_detection_indices[d]);
             })) {
        const size_t track_index = active_low_track_indices[match.track_index];
        const size_t detection_index = active_low_detection_indices[match.detection_index];
        const bool reacquired =
            tracks_[track_index].person.missed_frames > 0 || tracks_[track_index].person.occlusion_hold;
        if (reacquired && track_is_explicitly_locked(tracks_[track_index].person, options)) {
            diagnostics_.locked_subject_reacquired = true;
        }
        update_track_from_detection(tracks_[track_index], detections[detection_index], timestamp_ns, capture_ns,
                                    TrackState::Tracked, config_, true);
        track_matched[track_index] = true;
        detection_used[detection_index] = true;
        ++diagnostics_.low_confidence_matched_updates;
        ++diagnostics_.active_low_confidence_matched_updates;
    }

    std::vector<size_t> locked_low_track_indices;
    std::vector<Rect> locked_low_track_boxes;
    locked_low_track_indices.reserve(tracks_.size());
    locked_low_track_boxes.reserve(tracks_.size());

    for (size_t i = 0; i < tracks_.size(); ++i) {
        if (!track_matched[i] && track_is_explicitly_locked(tracks_[i].person, options) &&
            is_active_state(tracks_[i].person.state)) {
            locked_low_track_indices.push_back(i);
            locked_low_track_boxes.push_back(tracks_[i].person.box);
        }
    }

    std::vector<Rect> locked_low_detection_boxes;
    locked_low_detection_boxes.reserve(locked_low_detection_indices.size());
    for (const size_t detection_index : locked_low_detection_indices) {
        locked_low_detection_boxes.push_back(detections[detection_index].box);
    }

    const float locked_low_iou_threshold = std::max(0.05f, config_.match_thresh * 0.35f);
    for (const AssignmentMatch& match : greedy_spatial_match(
             locked_low_track_boxes, locked_low_detection_boxes, locked_low_iou_threshold, 0.85f,
             [&](size_t t, size_t d) {
                 return low_confidence_size_matches(locked_low_track_indices[t], locked_low_detection_indices[d]);
             })) {
        const size_t track_index = locked_low_track_indices[match.track_index];
        const size_t detection_index = locked_low_detection_indices[match.detection_index];
        if (tracks_[track_index].person.missed_frames > 0 || tracks_[track_index].person.occlusion_hold) {
            diagnostics_.locked_subject_reacquired = true;
        }
        update_track_from_detection(tracks_[track_index], detections[detection_index], timestamp_ns, capture_ns,
                                    TrackState::Tracked, config_, true);
        track_matched[track_index] = true;
        detection_used[detection_index] = true;
        ++diagnostics_.low_confidence_matched_updates;
        ++diagnostics_.locked_low_confidence_matched_updates;
    }

    for (size_t i = 0; i < tracks_.size(); ++i) {
        if (!track_matched[i] && is_active_state(tracks_[i].person.state)) {
            const uint32_t hold_age_ms = elapsed_milliseconds(tracks_[i].motion.measurement_timestamp_ns, timestamp_ns);
            if (hold_age_ms <= hold_ms_for_track(tracks_[i].person, options, config_)) {
                tracks_[i].person.state = TrackState::Tracked;
                tracks_[i].person.occlusion_hold = true;
                tracks_[i].person.occlusion_hold_age_ms = hold_age_ms;
            } else {
                tracks_[i].person.state = TrackState::Lost;
                tracks_[i].person.occlusion_hold = false;
                tracks_[i].person.occlusion_hold_age_ms = 0;
            }
        }
    }

    if (options.allow_new_tracks) {
        for (size_t high_index = 0; high_index < high_detection_indices.size(); ++high_index) {
            if (high_detection_matched[high_index]) {
                continue;
            }

            const size_t detection_index = high_detection_indices[high_index];
            const Detection& detection = detections[detection_index];
            if (detection.confidence < config_.new_track_thresh) {
                continue;
            }
            bool duplicate = false;
            for (size_t other = 0; other < detections.size() && !duplicate; ++other) {
                duplicate = detection_used[other] &&
                            intersection_over_union(detection.box, detections[other].box) > duplicate_detection_iou;
            }
            if (duplicate) {
                continue;
            }

            InternalTrack track;
            track.person.id = next_id_++;
            track.person.box = detection.box;
            track.person.confidence = detection.confidence;
            track.person.last_seen_ns = timestamp_ns;
            track.person.missed_frames = 0;
            track.person.occlusion_hold = false;
            track.person.occlusion_hold_age_ms = 0;
            track.person.low_confidence_update = false;
            track.person.state = TrackState::New;
            initiate_motion(track.motion, detection.box, timestamp_ns, capture_ns);
            tracks_.push_back(track);
            detection_used[detection_index] = true;
        }
    }

    for (InternalTrack& track : tracks_) {
        if (track.person.state == TrackState::Lost && track.person.missed_frames > config_.track_buffer_frames) {
            track.person.state = TrackState::Removed;
        }
    }

    tracks_.erase(std::remove_if(tracks_.begin(), tracks_.end(),
                                 [](const InternalTrack& track) { return track.person.state == TrackState::Removed; }),
                  tracks_.end());

    std::vector<PersonTrack> active_tracks;
    for (const InternalTrack& track : tracks_) {
        if (track_is_locked_or_unlocked(track.person, options) && is_active_track(track.person)) {
            active_tracks.push_back(track.person);
            if (track.person.occlusion_hold) {
                diagnostics_.occlusion_hold_active = true;
                diagnostics_.occlusion_hold_age_ms =
                    std::max(diagnostics_.occlusion_hold_age_ms, track.person.occlusion_hold_age_ms);
            }
        }
    }
    return active_tracks;
}

std::vector<PersonTrack> ByteTrackTracker::predict(uint64_t timestamp_ns, const TrackerUpdateOptions& options) {
    diagnostics_.occlusion_hold_active = false;
    diagnostics_.occlusion_hold_age_ms = 0;

    std::vector<PersonTrack> active_tracks;
    active_tracks.reserve(tracks_.size());

    for (InternalTrack& track : tracks_) {
        if (!track_is_locked_or_unlocked(track.person, options) || !is_active_state(track.person.state)) {
            continue;
        }

        const Rect predicted = predict_motion(track.motion, timestamp_ns, config_);
        if (predicted.valid()) {
            track.person.box = predicted;
        }

        if (track.person.missed_frames > 0 || track.person.occlusion_hold) {
            const uint32_t hold_age_ms = elapsed_milliseconds(track.motion.measurement_timestamp_ns, timestamp_ns);
            if (hold_age_ms > hold_ms_for_track(track.person, options, config_)) {
                track.person.state = TrackState::Lost;
                track.person.occlusion_hold = false;
                track.person.occlusion_hold_age_ms = 0;
                continue;
            }
            track.person.occlusion_hold = true;
            track.person.occlusion_hold_age_ms = hold_age_ms;
        }

        if (!is_active_track(track.person)) {
            continue;
        }

        if (track.person.occlusion_hold) {
            diagnostics_.occlusion_hold_active = true;
            diagnostics_.occlusion_hold_age_ms =
                std::max(diagnostics_.occlusion_hold_age_ms, track.person.occlusion_hold_age_ms);
        }
        active_tracks.push_back(track.person);
    }

    return active_tracks;
}

size_t ByteTrackTracker::active_track_count() const {
    return static_cast<size_t>(std::count_if(tracks_.begin(), tracks_.end(),
                                             [](const InternalTrack& track) { return is_active_track(track.person); }));
}

size_t ByteTrackTracker::lost_track_count() const {
    return static_cast<size_t>(std::count_if(tracks_.begin(), tracks_.end(), [](const InternalTrack& track) {
        return track.person.state == TrackState::Lost;
    }));
}

std::vector<PersonTrack> ByteTrackTracker::debug_tracks() const {
    std::vector<PersonTrack> tracks;
    tracks.reserve(tracks_.size());
    for (const InternalTrack& track : tracks_) {
        if (track.person.state != TrackState::Removed) {
            tracks.push_back(track.person);
        }
    }
    return tracks;
}

} // namespace autoframing
