#pragma once

#include "geometry.hpp"
#include "presenter_state.hpp"
#include "settings.hpp"
#include "tracker.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace autoframing {

// Lock Current Person rules for Auto-lock mode. Callers that leave them disabled keep the earlier auto-lock behaviour.
struct AutoLockRules {
    bool enabled = false;
    // A track matched in this call by a detection at least this confident is firm.
    float firm_confidence = 0.45f;
    // A detection at least this confident elsewhere can end a weak lock.
    float strong_confidence = 0.55f;
};

// A firm box that overlaps its track's anchor box by less than this IoU counts as movement.
inline constexpr float auto_lock_move_iou = 0.6f;
// Auto-lock acquires only a firm track that moved within this window.
inline constexpr uint64_t auto_lock_move_window_ns = 3000000000ULL;
// A lock without a firm match for this long is weak.
inline constexpr uint64_t auto_lock_weak_ns = 1000000000ULL;
// A firm detection overlapping a remembered spot's anchor by at least this IoU is the same spot.
inline constexpr float auto_lock_spot_iou = 0.6f;
// A spot unseen for longer than this starts its presence again.
inline constexpr uint64_t auto_lock_spot_gap_ns = 1500000000ULL;
// A spot present this long beside a firm lock is scenery.
inline constexpr uint64_t auto_lock_scenery_ns = 1000000000ULL;
// A detection overlapping a locked track's box by more than this IoU belongs to it.
inline constexpr float auto_lock_overlap_iou = 0.10f;
// Track and spot memory is forgotten after this long unseen, and bounded.
inline constexpr uint64_t auto_lock_memory_ns = 10000000000ULL;
inline constexpr size_t auto_lock_max_tracks = 32;
inline constexpr size_t auto_lock_max_spots = 64;
// A firm detection beside the lock is larger at this ratio to the locked area: the largest locked box's area now
// or its running average, whichever is larger.
inline constexpr float auto_lock_larger_area_ratio = 1.5f;
// A larger detection that stays in place this long takes the lock back.
inline constexpr uint64_t auto_lock_larger_hold_ns = 3000000000ULL;
// The running average covers the time since the lock, up to about this long.
inline constexpr uint64_t auto_lock_area_average_ns = 10000000000ULL;

struct AutoLockTrackMotion {
    int id = 0;
    Rect anchor;
    uint64_t moved_ns = 0;
    uint64_t firm_ns = 0;
    uint64_t seen_ns = 0;
};

struct AutoLockSpot {
    Rect anchor;
    uint64_t first_ns = 0;
    uint64_t last_ns = 0;
    bool scenery = false;
};

struct SubjectLockState {
    std::vector<int> locked_track_ids;
    bool locked_subject_lost = false;
    size_t ignored_detection_count = 0;
    bool auto_lock_suppressed_until_empty = false;
    uint64_t lost_since_ns = 0;
    // Auto-lock rule memory. It survives automatic releases; every other reset clears it.
    uint64_t locked_since_ns = 0;
    std::vector<AutoLockTrackMotion> track_motion;
    std::vector<AutoLockSpot> spots;
    // Times the larger detection beside the current lock; every release and reset clears these fields.
    Rect larger_anchor;
    uint64_t larger_since_ns = 0;
    uint64_t larger_seen_ns = 0;
    // Running average of the locked area over firm updates; every release and reset clears these fields.
    float locked_area_average = 0.0f;
    uint64_t locked_area_averaged_ns = 0;
    uint64_t locked_area_seen_ns = 0;
};

inline void reset_subject_lock(SubjectLockState& subject_lock, std::vector<int> ids = {},
                               bool suppressed_until_empty = false) {
    subject_lock = {};
    subject_lock.locked_track_ids = std::move(ids);
    subject_lock.auto_lock_suppressed_until_empty = suppressed_until_empty;
}

enum class SubjectLockReleaseReason { None, Missing, Scenery, Weak, Larger };

inline const char* subject_lock_release_reason_name(SubjectLockReleaseReason reason) {
    switch (reason) {
    case SubjectLockReleaseReason::Missing:
        return "missing";
    case SubjectLockReleaseReason::Scenery:
        return "scenery";
    case SubjectLockReleaseReason::Weak:
        return "weak";
    case SubjectLockReleaseReason::Larger:
        return "larger";
    case SubjectLockReleaseReason::None:
    default:
        return "none";
    }
}

struct SubjectLockRelease {
    bool released = false;
    uint64_t lost_ms = 0;
    std::vector<int> released_ids;
    SubjectLockReleaseReason reason = SubjectLockReleaseReason::None;
};

// Snapshot of an automatic acquisition before the same call can release it.
struct SubjectLockAcquisition {
    bool acquired = false;
    std::vector<PersonTrack> tracks;
    size_t candidate_count = 0;
    size_t track_count = 0;
};

inline SubjectLockRelease release_subject_lock_keeping_memory(SubjectLockState& subject_lock, uint64_t lost_ms,
                                                              SubjectLockReleaseReason reason) {
    SubjectLockRelease release{true, lost_ms, std::move(subject_lock.locked_track_ids), reason};
    auto track_motion = std::move(subject_lock.track_motion);
    auto spots = std::move(subject_lock.spots);
    reset_subject_lock(subject_lock);
    subject_lock.track_motion = std::move(track_motion);
    subject_lock.spots = std::move(spots);
    return release;
}

inline SubjectLockRelease reconcile_subject_lock_loss(const AutoFramingSettings& settings,
                                                      SubjectLockState& subject_lock, bool lost, uint64_t now_ns,
                                                      uint32_t auto_release_after_ms) {
    subject_lock.locked_subject_lost = lost;
    if (subject_lock.locked_track_ids.empty() || !lost) {
        subject_lock.lost_since_ns = 0;
        return {};
    }
    if (subject_lock.lost_since_ns == 0) {
        subject_lock.lost_since_ns = now_ns;
    }
    const uint64_t lost_ns = now_ns >= subject_lock.lost_since_ns ? now_ns - subject_lock.lost_since_ns : 0;
    if (settings.subject_lock_mode == SubjectLockMode::AutoLockFirstSubject &&
        lost_ns > static_cast<uint64_t>(auto_release_after_ms) * 1000000ULL) {
        return release_subject_lock_keeping_memory(subject_lock, lost_ns / 1000000ULL,
                                                   SubjectLockReleaseReason::Missing);
    }
    return {};
}

inline std::vector<int> sorted_unique_ids(std::vector<int> ids) {
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

inline std::string format_track_ids(std::vector<int> ids) {
    ids = sorted_unique_ids(std::move(ids));
    if (ids.empty()) {
        return "none";
    }

    std::string formatted;
    for (size_t i = 0; i < ids.size(); ++i) {
        if (i > 0) {
            formatted += ", ";
        }
        formatted += std::to_string(ids[i]);
    }
    return formatted;
}

inline bool track_id_is_locked(int id, const std::vector<int>& locked_ids) {
    return locked_ids.empty() || std::find(locked_ids.begin(), locked_ids.end(), id) != locked_ids.end();
}

inline std::vector<int> lock_ids_for_tracks(const std::vector<PersonTrack>& tracks, TrackingMode mode) {
    if (tracks.empty()) {
        return {};
    }

    std::vector<int> ids;
    if (mode == TrackingMode::Group) {
        ids.reserve(tracks.size());
        for (const PersonTrack& track : tracks) {
            ids.push_back(track.id);
        }
        return sorted_unique_ids(std::move(ids));
    }

    const PersonTrack* best = select_presenter_track(tracks);
    return {best->id};
}

inline std::vector<PersonTrack> filter_tracks_to_locked_ids(const std::vector<PersonTrack>& tracks,
                                                            const std::vector<int>& locked_track_ids) {
    if (locked_track_ids.empty()) {
        return tracks;
    }

    std::vector<PersonTrack> filtered;
    filtered.reserve(tracks.size());
    for (const PersonTrack& track : tracks) {
        if (track_id_is_locked(track.id, locked_track_ids)) {
            filtered.push_back(track);
        }
    }
    return filtered;
}

inline void record_subject_lock_acquisition(SubjectLockAcquisition* acquisition, const std::vector<int>& locked_ids,
                                            const std::vector<PersonTrack>& candidates, size_t track_count) {
    if (acquisition == nullptr || locked_ids.empty()) {
        return;
    }
    acquisition->acquired = true;
    acquisition->tracks = filter_tracks_to_locked_ids(candidates, locked_ids);
    std::sort(acquisition->tracks.begin(), acquisition->tracks.end(),
              [](const PersonTrack& a, const PersonTrack& b) { return a.id < b.id; });
    acquisition->candidate_count = candidates.size();
    acquisition->track_count = track_count;
}

inline size_t count_ignored_detections_for_lock(const std::vector<Detection>& detections,
                                                const std::vector<PersonTrack>& locked_active_tracks) {
    size_t ignored = 0;
    for (const Detection& detection : detections) {
        bool matched_locked_track = false;
        for (const PersonTrack& track : locked_active_tracks) {
            if (intersection_over_union(detection.box, track.box) > 0.10f) {
                matched_locked_track = true;
                break;
            }
        }
        if (!matched_locked_track) {
            ++ignored;
        }
    }
    return ignored;
}

inline bool auto_lock_track_is_firm(const PersonTrack& track, const AutoLockRules& rules) {
    return track.missed_frames == 0 && !track.low_confidence_update && track.confidence >= rules.firm_confidence;
}

inline const AutoLockTrackMotion* auto_lock_motion_for(const SubjectLockState& subject_lock, int id) {
    for (const AutoLockTrackMotion& motion : subject_lock.track_motion) {
        if (motion.id == id) {
            return &motion;
        }
    }
    return nullptr;
}

inline bool overlaps_any_track(const Rect& box, const std::vector<PersonTrack>& tracks) {
    for (const PersonTrack& track : tracks) {
        if (intersection_over_union(box, track.box) > auto_lock_overlap_iou) {
            return true;
        }
    }
    return false;
}

inline bool on_scenery_spot(const SubjectLockState& subject_lock, const Rect& box) {
    for (const AutoLockSpot& spot : subject_lock.spots) {
        if (spot.scenery && intersection_over_union(spot.anchor, box) >= auto_lock_spot_iou) {
            return true;
        }
    }
    return false;
}

// Remembers how each returned track moves and which firm detection positions stay in place. While the lock is firm
// on its subject, a position that stays beside it for auto_lock_scenery_ns is scenery.
inline void update_auto_lock_memory(SubjectLockState& subject_lock, const std::vector<Detection>& detections,
                                    const std::vector<PersonTrack>& tracks, uint64_t now_ns,
                                    const AutoLockRules& rules) {
    bool lock_firm = false;
    for (const PersonTrack& track : tracks) {
        const bool firm = auto_lock_track_is_firm(track, rules);
        lock_firm = lock_firm || firm;
        auto motion = std::find_if(subject_lock.track_motion.begin(), subject_lock.track_motion.end(),
                                   [&](const AutoLockTrackMotion& entry) { return entry.id == track.id; });
        if (motion == subject_lock.track_motion.end()) {
            if (firm) {
                subject_lock.track_motion.push_back({track.id, track.box, 0, now_ns, now_ns});
            }
            continue;
        }
        motion->seen_ns = now_ns;
        if (firm) {
            motion->firm_ns = now_ns;
            if (intersection_over_union(track.box, motion->anchor) < auto_lock_move_iou) {
                motion->anchor = track.box;
                motion->moved_ns = now_ns;
            }
        }
    }
    subject_lock.track_motion.erase(
        std::remove_if(subject_lock.track_motion.begin(), subject_lock.track_motion.end(),
                       [&](const AutoLockTrackMotion& entry) { return now_ns - entry.seen_ns > auto_lock_memory_ns; }),
        subject_lock.track_motion.end());
    if (subject_lock.track_motion.size() > auto_lock_max_tracks) {
        subject_lock.track_motion.erase(subject_lock.track_motion.begin(),
                                        subject_lock.track_motion.end() - auto_lock_max_tracks);
    }

    const bool mark_scenery = !subject_lock.locked_track_ids.empty() && lock_firm;
    for (const Detection& detection : detections) {
        if (detection.confidence < rules.firm_confidence) {
            continue;
        }
        auto spot = std::find_if(subject_lock.spots.begin(), subject_lock.spots.end(), [&](const AutoLockSpot& entry) {
            return intersection_over_union(entry.anchor, detection.box) >= auto_lock_spot_iou;
        });
        if (spot == subject_lock.spots.end()) {
            subject_lock.spots.push_back({detection.box, now_ns, now_ns, false});
            continue;
        }
        if (spot->last_ns == now_ns) {
            continue;
        }
        if (now_ns - spot->last_ns > auto_lock_spot_gap_ns) {
            spot->first_ns = now_ns;
        }
        spot->last_ns = now_ns;
        if (mark_scenery && spot->last_ns - spot->first_ns >= auto_lock_scenery_ns &&
            !overlaps_any_track(detection.box, tracks)) {
            spot->scenery = true;
        }
    }
    subject_lock.spots.erase(
        std::remove_if(subject_lock.spots.begin(), subject_lock.spots.end(),
                       [&](const AutoLockSpot& entry) { return now_ns - entry.last_ns > auto_lock_memory_ns; }),
        subject_lock.spots.end());
    if (subject_lock.spots.size() > auto_lock_max_spots) {
        subject_lock.spots.erase(subject_lock.spots.begin(), subject_lock.spots.end() - auto_lock_max_spots);
    }
}

// Auto-lock acquires a firm track only after it has moved recently, so scenery that is already in view is not locked.
// A track on a remembered scenery spot is not a candidate.
inline std::vector<PersonTrack> auto_lock_candidates(const SubjectLockState& subject_lock,
                                                     const std::vector<PersonTrack>& tracks, uint64_t now_ns,
                                                     const AutoLockRules& rules) {
    std::vector<PersonTrack> candidates;
    for (const PersonTrack& track : tracks) {
        const AutoLockTrackMotion* motion = auto_lock_motion_for(subject_lock, track.id);
        if (auto_lock_track_is_firm(track, rules) && motion != nullptr && motion->moved_ns != 0 &&
            now_ns - motion->moved_ns <= auto_lock_move_window_ns && !on_scenery_spot(subject_lock, track.box)) {
            candidates.push_back(track);
        }
    }
    return candidates;
}

// In Presenter mode Lock Current Person takes only the track that Lock Off would frame, and only when it is a
// candidate. Group mode locks every candidate.
inline std::vector<int> auto_lock_ids_for_candidates(const std::vector<PersonTrack>& candidates,
                                                     const std::vector<PersonTrack>& tracks, TrackingMode mode) {
    if (mode == TrackingMode::Group) {
        return lock_ids_for_tracks(candidates, mode);
    }

    const PersonTrack* choice = select_presenter_track(tracks);
    if (choice != nullptr && std::any_of(candidates.begin(), candidates.end(),
                                         [&](const PersonTrack& candidate) { return candidate.id == choice->id; })) {
        return {choice->id};
    }
    return {};
}

// The average keeps a briefly covered or seated person from looking small. It updates only when a locked track is
// firm, weights each update by the time since the previous one, and starts as a plain mean.
inline float auto_lock_reference_area(SubjectLockState& subject_lock, const std::vector<PersonTrack>& locked_tracks,
                                      uint64_t now_ns, const AutoLockRules& rules) {
    float locked_area = 0.0f;
    bool firm = false;
    for (const PersonTrack& track : locked_tracks) {
        locked_area = std::max(locked_area, track.box.area());
        firm = firm || auto_lock_track_is_firm(track, rules);
    }

    if (firm && subject_lock.locked_area_seen_ns == 0) {
        subject_lock.locked_area_average = locked_area;
        subject_lock.locked_area_seen_ns = now_ns;
    } else if (firm && now_ns > subject_lock.locked_area_seen_ns) {
        const uint64_t elapsed_ns = now_ns - subject_lock.locked_area_seen_ns;
        const uint64_t window_ns = std::min(subject_lock.locked_area_averaged_ns, auto_lock_area_average_ns);
        const float weight = static_cast<float>(elapsed_ns) / static_cast<float>(elapsed_ns + window_ns);
        subject_lock.locked_area_average += (locked_area - subject_lock.locked_area_average) * weight;
        subject_lock.locked_area_averaged_ns += elapsed_ns;
        subject_lock.locked_area_seen_ns = now_ns;
    }
    return std::max(locked_area, subject_lock.locked_area_average);
}

// Times the largest firm detection beside the lock with at least auto_lock_larger_area_ratio times the reference area.
// The timer restarts when it moves or is unseen for longer than auto_lock_spot_gap_ns.
inline bool auto_lock_larger_stayed(SubjectLockState& subject_lock, const std::vector<Detection>& detections,
                                    const std::vector<PersonTrack>& locked_tracks, uint64_t now_ns,
                                    const AutoLockRules& rules) {
    if (locked_tracks.empty()) {
        return false;
    }

    const float locked_area = auto_lock_reference_area(subject_lock, locked_tracks, now_ns, rules);

    const Detection* larger = nullptr;
    for (const Detection& detection : detections) {
        if (detection.confidence >= rules.firm_confidence && !overlaps_any_track(detection.box, locked_tracks) &&
            detection.box.area() >= auto_lock_larger_area_ratio * locked_area &&
            (larger == nullptr || detection.box.area() > larger->box.area())) {
            larger = &detection;
        }
    }
    if (larger == nullptr) {
        return false;
    }

    if (subject_lock.larger_seen_ns == 0 || now_ns - subject_lock.larger_seen_ns > auto_lock_spot_gap_ns ||
        intersection_over_union(larger->box, subject_lock.larger_anchor) < auto_lock_move_iou) {
        subject_lock.larger_anchor = larger->box;
        subject_lock.larger_since_ns = now_ns;
    }
    subject_lock.larger_seen_ns = now_ns;
    return now_ns - subject_lock.larger_since_ns >= auto_lock_larger_hold_ns;
}

// An auto lock ends when its track sits on remembered scenery, when a larger detection stays in place beside it,
// or when it has had no firm match for auto_lock_weak_ns while a confident detection that is not scenery is ignored
// elsewhere.
inline SubjectLockRelease reconcile_auto_lock_rules(SubjectLockState& subject_lock,
                                                    const std::vector<Detection>& detections,
                                                    const std::vector<PersonTrack>& locked_tracks, uint64_t now_ns,
                                                    const AutoLockRules& rules) {
    if (subject_lock.locked_since_ns == 0) {
        subject_lock.locked_since_ns = now_ns;
    }
    uint64_t firm_ns = subject_lock.locked_since_ns;
    for (const int id : subject_lock.locked_track_ids) {
        if (const AutoLockTrackMotion* motion = auto_lock_motion_for(subject_lock, id)) {
            firm_ns = std::max(firm_ns, motion->firm_ns);
        }
    }
    const uint64_t since_firm_ms = (now_ns - firm_ns) / 1000000ULL;
    for (const PersonTrack& track : locked_tracks) {
        if (on_scenery_spot(subject_lock, track.box)) {
            return release_subject_lock_keeping_memory(subject_lock, since_firm_ms, SubjectLockReleaseReason::Scenery);
        }
    }
    if (auto_lock_larger_stayed(subject_lock, detections, locked_tracks, now_ns, rules)) {
        const uint64_t held_ms = (now_ns - subject_lock.larger_since_ns) / 1000000ULL;
        auto release = release_subject_lock_keeping_memory(subject_lock, held_ms, SubjectLockReleaseReason::Larger);
        // The scenery memory was learned beside a wrong lock.
        subject_lock.spots.clear();
        return release;
    }
    if (now_ns - firm_ns < auto_lock_weak_ns) {
        return {};
    }
    for (const Detection& detection : detections) {
        if (detection.confidence >= rules.strong_confidence && !overlaps_any_track(detection.box, locked_tracks) &&
            !on_scenery_spot(subject_lock, detection.box)) {
            return release_subject_lock_keeping_memory(subject_lock, since_firm_ms, SubjectLockReleaseReason::Weak);
        }
    }
    return {};
}

inline TrackerUpdateOptions tracker_options_for_subject_lock(const AutoFramingSettings& settings,
                                                             const SubjectLockState& subject_lock) {
    TrackerUpdateOptions options;
    if (settings.subject_lock_mode != SubjectLockMode::Off && !subject_lock.locked_track_ids.empty()) {
        options.allow_new_tracks = false;
        options.locked_track_ids = subject_lock.locked_track_ids;
    }
    return options;
}

inline SubjectLockRelease reconcile_subject_lock_after_tracker_update(
    const AutoFramingSettings& settings, const std::vector<Detection>& detections, SubjectLockState& subject_lock,
    std::vector<PersonTrack>& active_tracks, uint64_t now_ns, uint32_t auto_release_after_ms,
    const AutoLockRules& rules = {}, SubjectLockAcquisition* acquisition = nullptr) {
    if (acquisition != nullptr) {
        *acquisition = {};
    }
    if (settings.subject_lock_mode == SubjectLockMode::Off) {
        reset_subject_lock(subject_lock);
        return {};
    }

    const bool auto_rules = settings.subject_lock_mode == SubjectLockMode::AutoLockFirstSubject && rules.enabled;
    if (auto_rules) {
        update_auto_lock_memory(subject_lock, detections, active_tracks, now_ns, rules);
    }
    if (settings.subject_lock_mode == SubjectLockMode::AutoLockFirstSubject) {
        if (subject_lock.auto_lock_suppressed_until_empty) {
            if (active_tracks.empty()) {
                subject_lock.auto_lock_suppressed_until_empty = false;
            }
        } else if (subject_lock.locked_track_ids.empty() && !active_tracks.empty()) {
            if (!auto_rules) {
                subject_lock.locked_track_ids = lock_ids_for_tracks(active_tracks, settings.tracking_mode);
                record_subject_lock_acquisition(acquisition, subject_lock.locked_track_ids, active_tracks,
                                                active_tracks.size());
            } else if (const auto candidates = auto_lock_candidates(subject_lock, active_tracks, now_ns, rules);
                       !candidates.empty()) {
                subject_lock.locked_track_ids =
                    auto_lock_ids_for_candidates(candidates, active_tracks, settings.tracking_mode);
                if (!subject_lock.locked_track_ids.empty()) {
                    subject_lock.locked_since_ns = now_ns;
                }
                record_subject_lock_acquisition(acquisition, subject_lock.locked_track_ids, candidates,
                                                active_tracks.size());
            }
        }
    }

    if (subject_lock.locked_track_ids.empty()) {
        subject_lock.locked_subject_lost = false;
        subject_lock.lost_since_ns = 0;
        subject_lock.ignored_detection_count = 0;
        return {};
    }

    auto locked_tracks = filter_tracks_to_locked_ids(active_tracks, subject_lock.locked_track_ids);
    if (auto_rules) {
        auto release = reconcile_auto_lock_rules(subject_lock, detections, locked_tracks, now_ns, rules);
        if (release.released) {
            return release;
        }
    }
    auto release =
        reconcile_subject_lock_loss(settings, subject_lock, locked_tracks.empty(), now_ns, auto_release_after_ms);
    if (release.released) {
        return release;
    }
    active_tracks = std::move(locked_tracks);
    subject_lock.ignored_detection_count = count_ignored_detections_for_lock(detections, active_tracks);
    return {};
}

inline SubjectLockRelease
reconcile_subject_lock_after_tracker_prediction(const AutoFramingSettings& settings, SubjectLockState& subject_lock,
                                                std::vector<PersonTrack>& active_tracks, uint64_t now_ns,
                                                uint32_t auto_release_after_ms, const AutoLockRules& rules = {},
                                                SubjectLockAcquisition* acquisition = nullptr) {
    if (acquisition != nullptr) {
        *acquisition = {};
    }
    if (settings.subject_lock_mode == SubjectLockMode::Off) {
        reset_subject_lock(subject_lock);
        return {};
    }

    if (settings.subject_lock_mode == SubjectLockMode::AutoLockFirstSubject) {
        if (subject_lock.auto_lock_suppressed_until_empty) {
            if (active_tracks.empty()) {
                subject_lock.auto_lock_suppressed_until_empty = false;
            }
        } else if (subject_lock.locked_track_ids.empty() && !active_tracks.empty() && !rules.enabled) {
            // With the rules enabled, auto-lock acquires only on detection updates.
            subject_lock.locked_track_ids = lock_ids_for_tracks(active_tracks, settings.tracking_mode);
            record_subject_lock_acquisition(acquisition, subject_lock.locked_track_ids, active_tracks,
                                            active_tracks.size());
        }
    }

    if (subject_lock.locked_track_ids.empty()) {
        subject_lock.locked_subject_lost = false;
        subject_lock.lost_since_ns = 0;
        return {};
    }

    auto locked_tracks = filter_tracks_to_locked_ids(active_tracks, subject_lock.locked_track_ids);
    auto release =
        reconcile_subject_lock_loss(settings, subject_lock, locked_tracks.empty(), now_ns, auto_release_after_ms);
    if (release.released) {
        return release;
    }
    active_tracks = std::move(locked_tracks);
    return {};
}

inline std::string subject_lock_acquired_log(const SubjectLockAcquisition& acquisition, uint32_t frame_width,
                                             uint32_t frame_height) {
    std::vector<int> ids;
    ids.reserve(acquisition.tracks.size());
    for (const PersonTrack& track : acquisition.tracks) {
        ids.push_back(track.id);
    }
    std::string line =
        "[obs-auto-framing] subject lock acquired automatically; ids=" + format_track_ids(std::move(ids)) +
        "; candidates=" + std::to_string(acquisition.candidate_count) +
        " tracks=" + std::to_string(acquisition.track_count) + "; frame=" + std::to_string(frame_width) + "x" +
        std::to_string(frame_height);

    // Boxes use whole source pixels and confidence uses two decimals independent of locale.
    const auto pixel = [](float value) { return std::to_string(std::isfinite(value) ? std::lround(value) : 0); };
    for (const PersonTrack& track : acquisition.tracks) {
        const Rect& box = track.box;
        const long confidence =
            std::isfinite(track.confidence) ? std::lround(std::clamp(track.confidence, 0.0f, 1.0f) * 100.0f) : 0;
        const long fraction = confidence % 100;
        line += "; track " + std::to_string(track.id) + " box=" + pixel(box.x) + "," + pixel(box.y) + "," +
                pixel(box.width) + "," + pixel(box.height) + " confidence=" + std::to_string(confidence / 100) + "." +
                (fraction < 10 ? "0" : "") + std::to_string(fraction);
    }
    return line;
}

inline std::string subject_lock_release_log(const SubjectLockRelease& release) {
    std::string line = "[obs-auto-framing] subject lock released automatically; reason=";
    line += subject_lock_release_reason_name(release.reason);
    switch (release.reason) {
    case SubjectLockReleaseReason::Missing:
        line += "; locked subject missing for " + std::to_string(release.lost_ms) + " ms";
        break;
    case SubjectLockReleaseReason::Scenery:
        line += "; locked subject is on a spot marked as scenery";
        break;
    case SubjectLockReleaseReason::Weak:
        line += "; no firm match for " + std::to_string(release.lost_ms) +
                " ms while a confident detection elsewhere was ignored";
        break;
    case SubjectLockReleaseReason::Larger:
        line +=
            "; a larger firm detection stayed in place beside the lock for " + std::to_string(release.lost_ms) + " ms";
        break;
    case SubjectLockReleaseReason::None:
        break;
    }
    return line + "; ids=" + format_track_ids(release.released_ids);
}

} // namespace autoframing
