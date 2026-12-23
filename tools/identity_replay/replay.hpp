#pragma once

#include "../composition_replay/replay.hpp"
#include "presenter_state.hpp"
#include "runtime_observation.hpp"
#include "subject_lock.hpp"

#include <cstring>
#include <optional>
#include <tuple>

namespace autoframing::identity_replay {

using composition_replay::CsvReader;
using composition_replay::enum_value;
using Call = RuntimeObservationTrackerCall;
using Kind = RuntimeObservationCallKind;

struct Options {
    // Replays every call with this Subject Lock mode instead of the recorded one.
    std::optional<SubjectLockMode> lock_mode;
    // Applies the Lock Current Person rules in Auto-lock mode, as the plugin does.
    bool auto_lock_rules = false;
};

struct Report {
    size_t rows = 0;
    size_t evaluable_rows = 0;
    size_t exact_rows = 0;
    size_t mismatch_rows = 0;
    uint64_t first_mismatch_sequence = 0;
    std::string first_mismatch_field;
    size_t recovered_calls = 0;
    size_t unrecoverable_gaps = 0;
    size_t resets = 0;
    size_t lock_restores = 0;
    size_t truncated_rows = 0;
    size_t nonfinite_values = 0;
    size_t max_detections = 0;
    size_t max_tracks = 0;
    size_t prev_checks = 0;
    size_t prev_check_failures = 0;
    // Counts every replayed call, including recovered calls.
    size_t lock_acquisitions = 0;
    size_t lock_releases_missing = 0;
    size_t lock_releases_scenery = 0;
    size_t lock_releases_weak = 0;
    size_t lock_releases_larger = 0;
};

template <typename T> T entry_number(std::string_view text, size_t& nonfinite) {
    if constexpr (std::is_same_v<T, bool>) {
        if (text == "0" || text == "1")
            return text == "1";
        throw std::runtime_error("Invalid identity boolean");
    } else {
        T value{};
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
            throw std::runtime_error("Invalid identity number");
        if constexpr (std::is_floating_point_v<T>) {
            if (!std::isfinite(value)) {
                ++nonfinite;
                value = 0;
            }
        }
        return value;
    }
}

inline std::vector<std::string_view> split(std::string_view text, char delimiter) {
    std::vector<std::string_view> parts;
    if (text.empty())
        return parts;
    for (;;) {
        const auto end = text.find(delimiter);
        parts.push_back(text.substr(0, end));
        if (end == std::string_view::npos)
            return parts;
        text.remove_prefix(end + 1);
    }
}

inline TrackingMode read_tracking_mode(const std::string& text) {
    return enum_value<TrackingMode>(text, {{"presenter", TrackingMode::Presenter}, {"group", TrackingMode::Group}});
}

inline SubjectLockMode read_lock_mode(const std::string& text) {
    return enum_value<SubjectLockMode>(text, {{"off", SubjectLockMode::Off},
                                              {"auto_lock_first_subject", SubjectLockMode::AutoLockFirstSubject},
                                              {"manual", SubjectLockMode::Manual}});
}

inline RuntimeObservationIdList read_ids(const std::string& text, size_t& nonfinite) {
    RuntimeObservationIdList ids;
    for (auto value : split(text, ';'))
        append_runtime_observation_identity_id(ids, entry_number<int>(value, nonfinite));
    if (ids.truncated)
        throw std::runtime_error("Recorded identity ID list exceeds its capacity");
    return ids;
}

inline RuntimeObservationLockState read_lock(const CsvReader& row, const std::string& prefix, size_t& nonfinite) {
    return {read_ids(row.text(prefix + "ids"), nonfinite), row.number<bool>(prefix + "lost"),
            row.number<uint64_t>(prefix + "lost_since_ns"), row.number<bool>(prefix + "suppressed"),
            row.number<size_t>(prefix + "ignored")};
}

inline Rect read_entry_box(const std::vector<std::string_view>& fields, size_t offset, size_t& nonfinite) {
    return {entry_number<float>(fields[offset], nonfinite), entry_number<float>(fields[offset + 1], nonfinite),
            entry_number<float>(fields[offset + 2], nonfinite), entry_number<float>(fields[offset + 3], nonfinite)};
}

inline Call read_call(const CsvReader& row, bool previous, size_t& nonfinite) {
    const std::string prefix = previous ? "prev_call_" : "call_";
    Call call;
    call.sequence = row.number<uint64_t>(prefix + "sequence");
    call.kind = enum_value<Kind>(row.text(prefix + "kind"),
                                 {{"none", Kind::None}, {"update", Kind::Update}, {"predict", Kind::Predict}});
    if (call.kind != Kind::None) {
        call.tracking_mode = read_tracking_mode(row.text(previous ? "prev_call_tracking_mode" : "tracking_mode"));
        call.lock_mode = read_lock_mode(row.text(previous ? "prev_call_subject_lock_mode" : "subject_lock_mode"));
    } else if (!previous || call.sequence != 0 || !row.text("prev_call_tracking_mode").empty() ||
               !row.text("prev_call_subject_lock_mode").empty()) {
        throw std::runtime_error("Unexpected empty tracker call");
    }
    call.reset_count = row.number<uint64_t>(previous ? "prev_call_reset_count" : "tracker_reset_count");
    call.lock_external_change_count =
        row.number<uint64_t>(previous ? "prev_call_lock_external_change_count" : "lock_external_change_count");
    call.now_ns = row.number<uint64_t>(prefix + "now_ns");
    call.capture_ns = row.number<uint64_t>(prefix + "capture_ns");
    call.auto_release_ms = row.number<uint32_t>(prefix + "auto_release_ms");
    const std::string cfg_prefix = previous ? "prev_cfg_" : "cfg_";
    visit_identity_config(call.config, [&](const char* name, auto& value) {
        using Value = std::decay_t<decltype(value)>;
        value = entry_number<Value>(row.text(cfg_prefix + name), nonfinite);
    });
    const auto detections = split(row.text(prefix + "detections"), ';');
    call.detections.count = row.number<size_t>(prefix + "detection_count");
    call.detections.truncated = row.number<bool>(prefix + "detections_truncated");
    if (detections.size() != call.detections.count || detections.size() > call.detections.values.size() ||
        (call.kind != Kind::Update && (!detections.empty() || call.capture_ns != 0 || call.detections.truncated)))
        throw std::runtime_error("Invalid tracker call detection list");
    for (size_t index = 0; index < detections.size(); ++index) {
        const auto fields = split(detections[index], ':');
        if (fields.size() != 6)
            throw std::runtime_error("Invalid identity detection");
        call.detections.values[index] = {read_entry_box(fields, 0, nonfinite),
                                         entry_number<float>(fields[4], nonfinite),
                                         entry_number<int>(fields[5], nonfinite)};
    }
    return call;
}

inline RuntimeObservationIdentity read_identity(const CsvReader& row, size_t& nonfinite) {
    if (row.text("tracking_algorithm") != "bytetrack")
        throw std::runtime_error("Identity replay requires ByteTrack");
    if (row.number<int>("schema_version") != 1)
        throw std::runtime_error("Unexpected identity schema version");
    RuntimeObservationIdentity identity;
    identity.call = read_call(row, false, nonfinite);
    identity.previous_call = read_call(row, true, nonfinite);
    identity.pre_lock = read_lock(row, "pre_lock_", nonfinite);
    identity.allow_new_tracks = row.number<bool>("opt_allow_new_tracks");
    identity.option_locked_ids = read_ids(row.text("opt_locked_ids"), nonfinite);
    identity.tracks.count = row.number<size_t>("track_count");
    identity.tracks.truncated = row.number<bool>("tracks_truncated");
    const auto tracks = split(row.text("tracks"), ';');
    if (tracks.size() != identity.tracks.count || tracks.size() > identity.tracks.values.size())
        throw std::runtime_error("Invalid identity track count");
    for (size_t index = 0; index < tracks.size(); ++index) {
        const auto fields = split(tracks[index], ':');
        if (fields.size() != 12)
            throw std::runtime_error("Invalid identity track");
        const auto state = enum_value<TrackState>(
            std::string(fields[11]),
            {{"New", TrackState::New}, {"Tracked", TrackState::Tracked}, {"Lost", TrackState::Lost}});
        identity.tracks.values[index] = {entry_number<int>(fields[0], nonfinite),
                                         read_entry_box(fields, 1, nonfinite),
                                         entry_number<float>(fields[5], nonfinite),
                                         entry_number<uint64_t>(fields[6], nonfinite),
                                         entry_number<uint32_t>(fields[7], nonfinite),
                                         entry_number<bool>(fields[8], nonfinite),
                                         entry_number<uint32_t>(fields[9], nonfinite),
                                         entry_number<bool>(fields[10], nonfinite),
                                         state};
    }
    identity.returned_ids = read_ids(row.text("returned_ids"), nonfinite);
    identity.lock = read_lock(row, "lock_", nonfinite);
    identity.released = row.number<bool>("lock_released");
    identity.released_ids = read_ids(row.text("lock_released_ids"), nonfinite);
    identity.release_lost_ms = row.number<uint64_t>("lock_release_lost_ms");
    identity.diagnostics = {row.number<size_t>("diag_low_confidence_matched_updates"),
                            row.number<size_t>("diag_active_low_confidence_matched_updates"),
                            row.number<size_t>("diag_locked_low_confidence_matched_updates"),
                            row.number<size_t>("diag_low_confidence_candidates"),
                            row.number<bool>("diag_occlusion_hold_active"),
                            row.number<uint32_t>("diag_occlusion_hold_age_ms"),
                            row.number<bool>("diag_locked_subject_reacquired"),
                            row.number<bool>("diag_recently_lost_track_recovery_active")};
    identity.presenter_track_id = row.number<int>("presenter_track_id");
    return identity;
}

inline bool same_float(float a, float b) { return std::memcmp(&a, &b, sizeof(a)) == 0; }

inline bool same_box(const Rect& a, const Rect& b) {
    return same_float(a.x, b.x) && same_float(a.y, b.y) && same_float(a.width, b.width) &&
           same_float(a.height, b.height);
}

inline std::array<uint32_t, 22> config_bits(const ByteTrackConfig& config) {
    std::array<uint32_t, 22> bits{};
    size_t index = 0;
    visit_identity_config(config, [&](const char*, auto value) {
        static_assert(sizeof(value) == sizeof(uint32_t));
        std::memcpy(&bits.at(index++), &value, sizeof(value));
    });
    return bits;
}

inline bool same_call(const Call& a, const Call& b) {
    if (config_bits(a.config) != config_bits(b.config))
        return false;
    if (std::tie(a.sequence, a.kind, a.tracking_mode, a.lock_mode, a.reset_count, a.lock_external_change_count,
                 a.now_ns, a.capture_ns, a.auto_release_ms, a.detections.count, a.detections.truncated) !=
        std::tie(b.sequence, b.kind, b.tracking_mode, b.lock_mode, b.reset_count, b.lock_external_change_count,
                 b.now_ns, b.capture_ns, b.auto_release_ms, b.detections.count, b.detections.truncated)) {
        return false;
    }
    for (size_t index = 0; index < a.detections.count; ++index) {
        const auto& x = a.detections.values[index];
        const auto& y = b.detections.values[index];
        if (!same_box(x.box, y.box) || !same_float(x.confidence, y.confidence) || x.class_id != y.class_id)
            return false;
    }
    return true;
}

inline bool same_track(const PersonTrack& a, const PersonTrack& b) {
    return same_box(a.box, b.box) && same_float(a.confidence, b.confidence) &&
           std::tie(a.id, a.last_seen_ns, a.missed_frames, a.occlusion_hold, a.occlusion_hold_age_ms,
                    a.low_confidence_update, a.state) == std::tie(b.id, b.last_seen_ns, b.missed_frames,
                                                                  b.occlusion_hold, b.occlusion_hold_age_ms,
                                                                  b.low_confidence_update, b.state);
}

inline bool same_ids(const RuntimeObservationIdList& recorded, const std::vector<int>& actual) {
    return std::equal(recorded.values.begin(), recorded.values.begin() + recorded.count, actual.begin(), actual.end());
}

inline void restore_lock(SubjectLockState& state, const RuntimeObservationLockState& recorded) {
    // The plugin changes a lock only through reset_subject_lock, which also clears the auto-lock rule memory.
    reset_subject_lock(state);
    state.locked_track_ids.assign(recorded.ids.values.begin(), recorded.ids.values.begin() + recorded.ids.count);
    state.locked_subject_lost = recorded.lost;
    state.lost_since_ns = recorded.lost_since_ns;
    state.auto_lock_suppressed_until_empty = recorded.suppressed;
    state.ignored_detection_count = recorded.ignored;
}

struct AppliedCall {
    TrackerUpdateOptions options;
    std::vector<PersonTrack> tracks;
    SubjectLockRelease release;
    SubjectLockAcquisition acquisition;
};

inline AppliedCall apply_call(ByteTrackTracker& tracker, SubjectLockState& lock, const Call& call,
                              const Options& options) {
    AutoFramingSettings settings;
    settings.subject_lock_mode = options.lock_mode.value_or(call.lock_mode);
    settings.tracking_mode = call.tracking_mode;
    const AutoLockRules rules{options.auto_lock_rules, call.config.track_high_thresh, call.config.new_track_thresh};
    AppliedCall result;
    result.options = tracker_options_for_subject_lock(settings, lock);
    tracker.set_config(call.config);
    if (call.kind == Kind::Update) {
        const std::vector<Detection> detections(call.detections.values.begin(),
                                                call.detections.values.begin() + call.detections.count);
        result.tracks = tracker.update_at(detections, call.capture_ns != 0 ? call.capture_ns : call.now_ns, call.now_ns,
                                          result.options);
        result.release = reconcile_subject_lock_after_tracker_update(
            settings, detections, lock, result.tracks, call.now_ns, call.auto_release_ms, rules, &result.acquisition);
    } else {
        result.tracks = tracker.predict(call.now_ns, result.options);
        result.release = reconcile_subject_lock_after_tracker_prediction(
            settings, lock, result.tracks, call.now_ns, call.auto_release_ms, rules, &result.acquisition);
    }
    return result;
}

inline void count_lock_events(Report& report, const AppliedCall& call) {
    report.lock_acquisitions += call.acquisition.acquired;
    report.lock_releases_missing += call.release.reason == SubjectLockReleaseReason::Missing;
    report.lock_releases_scenery += call.release.reason == SubjectLockReleaseReason::Scenery;
    report.lock_releases_weak += call.release.reason == SubjectLockReleaseReason::Weak;
    report.lock_releases_larger += call.release.reason == SubjectLockReleaseReason::Larger;
}

inline std::vector<int> track_ids(const std::vector<PersonTrack>& tracks) {
    std::vector<int> ids;
    ids.reserve(tracks.size());
    for (const auto& track : tracks)
        ids.push_back(track.id);
    return ids;
}

inline bool same_diagnostics(const TrackerDiagnostics& a, const TrackerDiagnostics& b) {
    return std::tie(a.low_confidence_matched_updates, a.active_low_confidence_matched_updates,
                    a.locked_low_confidence_matched_updates, a.low_confidence_candidates, a.occlusion_hold_active,
                    a.occlusion_hold_age_ms, a.locked_subject_reacquired, a.recently_lost_track_recovery_active) ==
           std::tie(b.low_confidence_matched_updates, b.active_low_confidence_matched_updates,
                    b.locked_low_confidence_matched_updates, b.low_confidence_candidates, b.occlusion_hold_active,
                    b.occlusion_hold_age_ms, b.locked_subject_reacquired, b.recently_lost_track_recovery_active);
}

inline const char* first_difference(const RuntimeObservationIdentity& expected, const AppliedCall& actual,
                                    const std::vector<PersonTrack>& debug, const SubjectLockState& lock,
                                    const TrackerDiagnostics& diagnostics, const PersonTrack* presenter,
                                    int v1_presenter, const std::optional<Rect>& v5_box) {
    if (expected.allow_new_tracks != actual.options.allow_new_tracks)
        return "opt_allow_new_tracks";
    if (!same_ids(expected.option_locked_ids, actual.options.locked_track_ids))
        return "opt_locked_ids";
    if (expected.tracks.count != debug.size())
        return "track_count";
    if (!std::equal(debug.begin(), debug.end(), expected.tracks.values.begin(), same_track))
        return "tracks";
    if (!same_ids(expected.returned_ids, track_ids(actual.tracks)))
        return "returned_ids";
    if (!same_ids(expected.lock.ids, lock.locked_track_ids))
        return "lock_ids";
    if (expected.lock.lost != lock.locked_subject_lost)
        return "lock_lost";
    if (expected.lock.lost_since_ns != lock.lost_since_ns)
        return "lock_lost_since_ns";
    if (expected.lock.suppressed != lock.auto_lock_suppressed_until_empty)
        return "lock_suppressed";
    if (expected.lock.ignored != lock.ignored_detection_count)
        return "lock_ignored";
    if (expected.released != actual.release.released)
        return "lock_released";
    if (!same_ids(expected.released_ids, actual.release.released_ids))
        return "lock_released_ids";
    if (expected.release_lost_ms != actual.release.lost_ms)
        return "lock_release_lost_ms";
    if (!same_diagnostics(expected.diagnostics, diagnostics))
        return "diag";
    const int presenter_id = presenter != nullptr ? presenter->id : -1;
    if (presenter_id != expected.presenter_track_id)
        return "presenter_track_id";
    if (presenter_id != v1_presenter)
        return "v1.presenter_track_id";
    if (v5_box && (presenter == nullptr || !same_box(*v5_box, presenter->box)))
        return "v5.replay_subject";
    return nullptr;
}

inline void write_ids(std::ostream& out, const std::vector<int>& ids) {
    const char* separator = "";
    for (int id : ids) {
        out << separator << id;
        separator = ";";
    }
}

inline Report replay(std::istream& v1, std::istream& v5, std::istream& sidecar, std::ostream& out,
                     const Options& options = {}) {
    CsvReader live(v1, runtime_observation_csv_header());
    CsvReader composition(v5, presenter_state_csv_header());
    CsvReader identity_csv(sidecar, identity_state_csv_header());
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<double>::max_digits10)
        << "sample_sequence,observation_timestamp_ns,source_width,source_height,call_sequence,call_kind,"
           "call_capture_ns,recovered_calls,reset,lock_restored,evaluable,exact,presenter_track_id,presenter_x,"
           "presenter_y,presenter_width,presenter_height,active_ids,lost_ids,lock_mode,lock_ids,lock_lost,"
           "lock_released,detection_count,detections,lock_acquired,lock_acquired_ids,lock_release_reason\n";

    Report report;
    ByteTrackTracker tracker;
    SubjectLockState lock;
    Call last;
    uint64_t last_sample_sequence = 0;
    bool evaluable = true;
    for (;;) {
        const bool have_live = live.next();
        const bool have_composition = composition.next();
        const bool have_identity = identity_csv.next();
        if (!have_live && !have_composition && !have_identity)
            break;
        if (!have_live || !have_composition || !have_identity)
            throw std::runtime_error("Missing session CSV row");
        const uint64_t sequence = live.number<uint64_t>("sample_sequence");
        const uint64_t timestamp = live.number<uint64_t>("observation_timestamp_ns");
        if (sequence <= last_sample_sequence || sequence != composition.number<uint64_t>("sample_sequence") ||
            sequence != identity_csv.number<uint64_t>("sample_sequence") ||
            timestamp != composition.number<uint64_t>("observation_timestamp_ns") ||
            timestamp != identity_csv.number<uint64_t>("observation_timestamp_ns") ||
            live.text("session_id") != composition.text("session_id") ||
            live.text("session_id") != identity_csv.text("session_id")) {
            throw std::runtime_error("Session CSV rows do not pair");
        }
        last_sample_sequence = sequence;
        const size_t nonfinite_before = report.nonfinite_values;
        const RuntimeObservationIdentity identity = read_identity(identity_csv, report.nonfinite_values);
        const Call& call = identity.call;
        const Call& prev = identity.previous_call;
        if (call.sequence <= last.sequence || call.reset_count < last.reset_count ||
            call.lock_external_change_count < last.lock_external_change_count) {
            throw std::runtime_error("Tracker call sequence or counters regressed");
        }
        ++report.rows;
        report.max_detections = std::max({report.max_detections, call.detections.count, prev.detections.count});
        report.max_tracks = std::max(report.max_tracks, identity.tracks.count);
        if (identity.tracks.truncated || call.detections.truncated || prev.detections.truncated) {
            evaluable = false;
            ++report.truncated_rows;
        }
        const uint64_t step = call.sequence - last.sequence;
        bool bad_previous = false;
        bool recovered = false;
        bool reset = false;
        const auto reset_if_needed = [&](const Call& next) {
            if (next.reset_count > last.reset_count) {
                tracker.reset();
                reset_subject_lock(lock);
                ++report.resets;
                reset = true;
            }
        };
        if (step == 1 && last.sequence != 0) {
            ++report.prev_checks;
            bad_previous = !same_call(prev, last);
            if (bad_previous)
                ++report.prev_check_failures;
        } else if (step >= 2) {
            if (step == 2 && prev.sequence == last.sequence + 1 && prev.kind != Kind::None &&
                prev.lock_external_change_count == last.lock_external_change_count &&
                prev.reset_count >= last.reset_count && prev.reset_count <= call.reset_count) {
                reset_if_needed(prev);
                count_lock_events(report, apply_call(tracker, lock, prev, options));
                last = prev;
                ++report.recovered_calls;
                recovered = true;
            } else {
                ++report.unrecoverable_gaps;
                evaluable = false;
            }
        }
        reset_if_needed(call);
        const bool lock_restored = call.lock_external_change_count != last.lock_external_change_count;
        if (lock_restored) {
            restore_lock(lock, identity.pre_lock);
            ++report.lock_restores;
        }
        const AppliedCall actual = apply_call(tracker, lock, call, options);
        count_lock_events(report, actual);
        last = call;
        const auto debug = tracker.debug_tracks();
        const PersonTrack* presenter =
            call.tracking_mode == TrackingMode::Presenter ? select_presenter_track(actual.tracks) : nullptr;
        std::optional<Rect> v5_box;
        if (composition.text("subject_kind") == "SingleTrack") {
            const auto read = [&](const char* name) {
                return entry_number<float>(composition.text(name), report.nonfinite_values);
            };
            v5_box = {read("replay_subject_x"), read("replay_subject_y"), read("replay_subject_width"),
                      read("replay_subject_height")};
        }
        bool exact = false;
        if (evaluable) {
            ++report.evaluable_rows;
            const char* field = first_difference(identity, actual, debug, lock, tracker.diagnostics(), presenter,
                                                 live.number<int>("presenter_track_id"), v5_box);
            if (field == nullptr && report.nonfinite_values != nonfinite_before)
                field = "nonfinite_values";
            if (field == nullptr && bad_previous)
                field = "prev_call";
            exact = field == nullptr;
            if (exact) {
                ++report.exact_rows;
            } else if (++report.mismatch_rows == 1) {
                report.first_mismatch_sequence = sequence;
                report.first_mismatch_field = field;
            }
        }

        const Rect box = presenter != nullptr ? presenter->box : Rect{};
        const int id = presenter != nullptr ? presenter->id : -1;
        out << sequence << ',' << timestamp << ',' << live.number<uint32_t>("source_width") << ','
            << live.number<uint32_t>("source_height") << ',' << call.sequence << ',' << identity_csv.text("call_kind")
            << ',' << call.capture_ns << ',' << recovered << ',' << reset << ',' << lock_restored << ',' << evaluable
            << ',' << exact << ',' << id << ',' << static_cast<double>(box.x) << ',' << static_cast<double>(box.y)
            << ',' << static_cast<double>(box.width) << ',' << static_cast<double>(box.height) << ',';
        write_ids(out, track_ids(actual.tracks));
        out << ',';
        std::vector<int> lost;
        for (const PersonTrack& track : debug) {
            if (track.state == TrackState::Lost)
                lost.push_back(track.id);
        }
        write_ids(out, lost);
        out << ','
            << (options.lock_mode ? subject_lock_mode_to_string(*options.lock_mode) : live.text("subject_lock_mode"))
            << ',';
        write_ids(out, lock.locked_track_ids);
        out << ',' << lock.locked_subject_lost << ',' << actual.release.released << ',' << call.detections.count << ','
            << identity_csv.text("call_detections") << ',' << actual.acquisition.acquired << ',';
        write_ids(out, track_ids(actual.acquisition.tracks));
        out << ',' << subject_lock_release_reason_name(actual.release.reason) << '\n';
    }
    if (!out)
        throw std::runtime_error("Identity replay CSV write failed");
    return report;
}

inline void write_report(std::ostream& out, const Report& r) {
    out.imbue(std::locale::classic());
    out << "{\n  \"rows\": " << r.rows << ",\n  \"evaluable_rows\": " << r.evaluable_rows
        << ",\n  \"exact_rows\": " << r.exact_rows << ",\n  \"mismatch_rows\": " << r.mismatch_rows
        << ",\n  \"first_mismatch\": ";
    if (r.first_mismatch_field.empty())
        out << "null";
    else
        out << "{\"sample_sequence\": " << r.first_mismatch_sequence << ", \"field\": \"" << r.first_mismatch_field
            << "\"}";
    out << ",\n  \"recovered_calls\": " << r.recovered_calls << ",\n  \"unrecoverable_gaps\": " << r.unrecoverable_gaps
        << ",\n  \"resets\": " << r.resets << ",\n  \"lock_restores\": " << r.lock_restores
        << ",\n  \"truncated_rows\": " << r.truncated_rows << ",\n  \"nonfinite_values\": " << r.nonfinite_values
        << ",\n  \"max_detections\": " << r.max_detections << ",\n  \"max_tracks\": " << r.max_tracks
        << ",\n  \"prev_checks\": " << r.prev_checks << ",\n  \"prev_check_failures\": " << r.prev_check_failures
        << ",\n  \"lock_acquisitions\": " << r.lock_acquisitions
        << ",\n  \"lock_releases_missing\": " << r.lock_releases_missing
        << ",\n  \"lock_releases_scenery\": " << r.lock_releases_scenery
        << ",\n  \"lock_releases_weak\": " << r.lock_releases_weak
        << ",\n  \"lock_releases_larger\": " << r.lock_releases_larger << "\n}\n";
    if (!out)
        throw std::runtime_error("Identity replay report write failed");
}

} // namespace autoframing::identity_replay
