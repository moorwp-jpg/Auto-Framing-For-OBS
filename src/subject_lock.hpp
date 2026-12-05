#pragma once

#include "geometry.hpp"
#include "presenter_state.hpp"
#include "settings.hpp"
#include "tracker.hpp"

#include <algorithm>
#include <cstdint>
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
};

inline void reset_subject_lock(SubjectLockState& subject_lock, std::vector<int> ids = {},
                               bool suppressed_until_empty = false) {
    subject_lock = {};
    subject_lock.locked_track_ids = std::move(ids);
    subject_lock.auto_lock_suppressed_until_empty = suppressed_until_empty;
}

struct SubjectLockRelease {
    bool released = false;
    uint64_t lost_ms = 0;
    std::vector<int> released_ids;
};

inline SubjectLockRelease release_subject_lock_keeping_memory(SubjectLockState& subject_lock, uint64_t lost_ms) {
    SubjectLockRelease release{true, lost_ms, std::move(subject_lock.locked_track_ids)};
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
        return release_subject_lock_keeping_memory(subject_lock, lost_ns / 1000000ULL);
    }
    return {};
}

inline std::vector<int> sorted_unique_ids(std::vector<int> ids) {
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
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
inline std::vector<PersonTrack> auto_lock_candidates(const SubjectLockState& subject_lock,
                                                     const std::vector<PersonTrack>& tracks, uint64_t now_ns,
                                                     const AutoLockRules& rules) {
    std::vector<PersonTrack> candidates;
    for (const PersonTrack& track : tracks) {
        const AutoLockTrackMotion* motion = auto_lock_motion_for(subject_lock, track.id);
        if (auto_lock_track_is_firm(track, rules) && motion != nullptr && motion->moved_ns != 0 &&
            now_ns - motion->moved_ns <= auto_lock_move_window_ns) {
            candidates.push_back(track);
        }
    }
    return candidates;
}

// An auto lock ends when its track sits on remembered scenery, or when it has had no firm match for auto_lock_weak_ns
// while a confident detection that is not scenery is ignored elsewhere.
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
            return release_subject_lock_keeping_memory(subject_lock, since_firm_ms);
        }
    }
    if (now_ns - firm_ns < auto_lock_weak_ns) {
        return {};
    }
    for (const Detection& detection : detections) {
        if (detection.confidence >= rules.strong_confidence && !overlaps_any_track(detection.box, locked_tracks) &&
            !on_scenery_spot(subject_lock, detection.box)) {
            return release_subject_lock_keeping_memory(subject_lock, since_firm_ms);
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

inline SubjectLockRelease reconcile_subject_lock_after_tracker_update(const AutoFramingSettings& settings,
                                                                      const std::vector<Detection>& detections,
                                                                      SubjectLockState& subject_lock,
                                                                      std::vector<PersonTrack>& active_tracks,
                                                                      uint64_t now_ns, uint32_t auto_release_after_ms,
                                                                      const AutoLockRules& rules = {}) {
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
            } else if (const auto candidates = auto_lock_candidates(subject_lock, active_tracks, now_ns, rules);
                       !candidates.empty()) {
                subject_lock.locked_track_ids = lock_ids_for_tracks(candidates, settings.tracking_mode);
                subject_lock.locked_since_ns = now_ns;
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
                                                uint32_t auto_release_after_ms, const AutoLockRules& rules = {}) {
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

} // namespace autoframing
