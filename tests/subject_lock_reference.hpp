#pragma once

#include "geometry.hpp"
#include "presenter_state.hpp"
#include "settings.hpp"
#include "tracker.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

// Frozen from BASE 6e7b8ad; only namespace, includes and formatting differ.
namespace autoframing::subject_lock_reference {

struct SubjectLockState {
    std::vector<int> locked_track_ids;
    bool locked_subject_lost = false;
    size_t ignored_detection_count = 0;
    bool auto_lock_suppressed_until_empty = false;
};

std::vector<int> sorted_unique_ids(std::vector<int> ids) {
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

bool track_id_is_locked(int id, const std::vector<int>& locked_ids) {
    return locked_ids.empty() || std::find(locked_ids.begin(), locked_ids.end(), id) != locked_ids.end();
}

std::vector<int> lock_ids_for_tracks(const std::vector<PersonTrack>& tracks, TrackingMode mode) {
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

std::vector<PersonTrack> filter_tracks_to_locked_ids(const std::vector<PersonTrack>& tracks,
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

size_t count_ignored_detections_for_lock(const std::vector<Detection>& detections,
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

TrackerUpdateOptions tracker_options_for_subject_lock(const AutoFramingSettings& settings,
                                                      const SubjectLockState& subject_lock) {
    TrackerUpdateOptions options;
    if (settings.subject_lock_mode != SubjectLockMode::Off && !subject_lock.locked_track_ids.empty()) {
        options.allow_new_tracks = false;
        options.locked_track_ids = subject_lock.locked_track_ids;
    }
    return options;
}

void reconcile_subject_lock_after_tracker_update(const AutoFramingSettings& settings,
                                                 const std::vector<Detection>& detections,
                                                 SubjectLockState& subject_lock,
                                                 std::vector<PersonTrack>& active_tracks) {
    if (settings.subject_lock_mode == SubjectLockMode::Off) {
        subject_lock = {};
        return;
    }

    if (settings.subject_lock_mode == SubjectLockMode::AutoLockFirstSubject) {
        if (subject_lock.auto_lock_suppressed_until_empty) {
            if (active_tracks.empty()) {
                subject_lock.auto_lock_suppressed_until_empty = false;
            }
        } else if (subject_lock.locked_track_ids.empty() && !active_tracks.empty()) {
            subject_lock.locked_track_ids = lock_ids_for_tracks(active_tracks, settings.tracking_mode);
        }
    }

    if (subject_lock.locked_track_ids.empty()) {
        subject_lock.locked_subject_lost = false;
        subject_lock.ignored_detection_count = 0;
        return;
    }

    active_tracks = filter_tracks_to_locked_ids(active_tracks, subject_lock.locked_track_ids);
    subject_lock.locked_subject_lost = active_tracks.empty();
    subject_lock.ignored_detection_count = count_ignored_detections_for_lock(detections, active_tracks);
}

void reconcile_subject_lock_after_tracker_prediction(const AutoFramingSettings& settings,
                                                     SubjectLockState& subject_lock,
                                                     std::vector<PersonTrack>& active_tracks) {
    if (settings.subject_lock_mode == SubjectLockMode::Off) {
        subject_lock = {};
        return;
    }

    if (settings.subject_lock_mode == SubjectLockMode::AutoLockFirstSubject) {
        if (subject_lock.auto_lock_suppressed_until_empty) {
            if (active_tracks.empty()) {
                subject_lock.auto_lock_suppressed_until_empty = false;
            }
        } else if (subject_lock.locked_track_ids.empty() && !active_tracks.empty()) {
            subject_lock.locked_track_ids = lock_ids_for_tracks(active_tracks, settings.tracking_mode);
        }
    }

    if (subject_lock.locked_track_ids.empty()) {
        subject_lock.locked_subject_lost = false;
        return;
    }

    active_tracks = filter_tracks_to_locked_ids(active_tracks, subject_lock.locked_track_ids);
    subject_lock.locked_subject_lost = active_tracks.empty();
}

} // namespace autoframing::subject_lock_reference
