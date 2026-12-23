#include "replay.hpp"

#include <fstream>
#include <iostream>
#include <random>
#include <set>

namespace {

using namespace autoframing;
using namespace autoframing::identity_replay;
constexpr size_t reset_tick = 113;
constexpr size_t lock_change_tick = 39;
constexpr size_t truncate_tick = 72;

void require(bool ok, const std::string& message) {
    if (!ok)
        throw std::runtime_error(message);
}

struct Session {
    std::ostringstream live;
    std::ostringstream presenter;
    std::ostringstream identity;
    uint64_t rows = 0;
    Report lock_events;

    Session() {
        live << runtime_observation_csv_header() << '\n';
        presenter << presenter_state_csv_header() << '\n';
        identity << identity_state_csv_header() << '\n';
    }

    void record(const RuntimeObservationSample& sample) {
        ++rows;
        const std::string id = "synthetic,\"identity\"";
        live << serialize_runtime_observation_sample(id, rows, sample, {rows, rows, 0, 0}) << '\n';
        presenter << serialize_presenter_state_sample(id, rows, sample) << '\n';
        identity << serialize_identity_state_sample(id, rows, sample) << '\n';
    }

    Report run() const {
        std::istringstream live_input(live.str());
        std::istringstream presenter_input(presenter.str());
        std::istringstream identity_input(identity.str());
        std::ostringstream output;
        return replay(live_input, presenter_input, identity_input, output);
    }

    void write(const std::filesystem::path& path) const {
        std::filesystem::create_directories(path);
        const auto write_csv = [&](const char* name, const std::ostringstream& content) {
            std::ofstream file(path / name, std::ios::binary);
            file << content.str();
            file.close();
            require(static_cast<bool>(file), "Writing test session failed");
        };
        write_csv(runtime_observation_csv_filename, live);
        write_csv(presenter_state_csv_filename, presenter);
        write_csv(identity_state_csv_filename, identity);
    }
};

void copy_ids(RuntimeObservationIdList& out, const std::vector<int>& ids) {
    for (const int id : ids)
        append_runtime_observation_identity_id(out, id);
}

Session simulate(TrackingMode mode, SubjectLockMode lock_mode, const std::set<size_t>& drops = {},
                 bool truncate = false) {
    Session session;
    AutoFramingSettings settings;
    settings.tracking_mode = mode;
    settings.subject_lock_mode = lock_mode;
    ByteTrackTracker tracker;
    SubjectLockState lock;
    Call previous;
    std::mt19937 random(0x183711u);
    const auto jitter = [&] { return static_cast<float>(random() % 257) / 43.0f; };
    const uint64_t start = 4200000000000;
    uint64_t reset_count = 0;
    uint64_t external_change_count = 0;
    for (size_t tick = 0; tick < 230; ++tick) {
        if (tick == reset_tick) {
            tracker.reset();
            reset_subject_lock(lock);
            ++reset_count;
        }
        if (tick == lock_change_tick) {
            // Model an explicit manual lock or a user's unlock during auto-lock.
            const std::vector<int> ids =
                lock_mode == SubjectLockMode::Manual ? std::vector<int>{1} : std::vector<int>{};
            reset_subject_lock(lock, ids, lock_mode == SubjectLockMode::AutoLockFirstSubject);
            ++external_change_count;
        }
        RuntimeObservationSample sample;
        sample.source_width = 1920;
        sample.source_height = 1080;
        sample.observation_timestamp_ns = start + tick * 33333333;
        set_runtime_observation_text(sample.subject_lock_mode, subject_lock_mode_to_string(lock_mode));
        auto& record = sample.identity;
        auto& call = record.call;
        record.pre_lock = capture_runtime_observation_lock(lock);
        const auto options = tracker_options_for_subject_lock(settings, lock);
        record.allow_new_tracks = options.allow_new_tracks;
        copy_ids(record.option_locked_ids, options.locked_track_ids);
        call.sequence = tick + 1;
        call.now_ns = sample.observation_timestamp_ns;
        call.tracking_mode = mode;
        call.lock_mode = lock_mode;
        call.reset_count = reset_count;
        call.lock_external_change_count = external_change_count;
        auto config = bytetrack_config_from_settings(settings);
        call.auto_release_ms = config.locked_recently_lost_recovery_ms;
        const bool burst = tick >= 3 && tick <= 5;
        const bool has_result = burst || (tick > 5 && tick % 3 == 0 && (tick < 160 || tick >= 210));
        call.kind = has_result ? Kind::Update : Kind::Predict;
        std::vector<Detection> detections;
        if (has_result) {
            if (tick < 50 || tick >= 130)
                detections.push_back({{140 + jitter() + static_cast<float>(tick % 13), 90, 180, 480},
                                      tick % 7 == 0 ? 0.0871231189f : 0.907314837f,
                                      0});
            detections.push_back({{780 + jitter(), 129, 129, 402}, 0.762198568f, 0});
            if (tick % 4 == 0)
                detections.push_back({{1180 + jitter(), 520, 62, 97}, 0.178698731f, 0});
            if (truncate && tick == truncate_tick) {
                for (int i = 0; i < 35; ++i)
                    detections.push_back({{50.0f + i * 50.0f, 875, 12, 25}, 0.09f, 0});
            }
            call.capture_ns = call.now_ns - (burst ? 1610000000 : 140000000);
            config.detection_result_latency_ms = static_cast<uint32_t>((call.now_ns - call.capture_ns) / 1000000);
        }
        tracker.set_config(config);
        SubjectLockRelease release;
        std::vector<PersonTrack> returned;
        if (has_result) {
            returned = tracker.update_at(detections, call.capture_ns != 0 ? call.capture_ns : call.now_ns, call.now_ns,
                                         options);
            release = reconcile_subject_lock_after_tracker_update(settings, detections, lock, returned, call.now_ns,
                                                                  call.auto_release_ms);
        } else {
            returned = tracker.predict(call.now_ns, options);
            release = reconcile_subject_lock_after_tracker_prediction(settings, lock, returned, call.now_ns,
                                                                      call.auto_release_ms);
        }
        call.config = tracker.config();
        call.detections.capture(detections);
        const auto debug = tracker.debug_tracks();
        record.tracks.capture(debug);
        copy_ids(record.returned_ids, track_ids(returned));
        record.lock = capture_runtime_observation_lock(lock);
        record.released = release.released;
        record.release_lost_ms = release.lost_ms;
        copy_ids(record.released_ids, release.released_ids);
        record.diagnostics = tracker.diagnostics();
        const PersonTrack* presenter = mode == TrackingMode::Presenter ? select_presenter_track(returned) : nullptr;
        record.presenter_track_id = presenter ? presenter->id : -1;
        record.previous_call = previous;
        previous = call;

        sample.presenter_state = make_presenter_state(returned, mode, PoseFramingMode::Off, nullptr);
        sample.presenter_track_id = record.presenter_track_id;
        if (presenter)
            sample.presenter_box = presenter->box;
        sample.active_track_count = returned.size();
        sample.lost_track_count = tracker.lost_track_count();
        for (const auto& track : returned)
            add_runtime_observation_id(sample.active_track_ids, track.id);
        for (const auto& track : debug)
            if (track.state == TrackState::Lost)
                add_runtime_observation_id(sample.lost_track_ids, track.id);
        sample.locked_track_ids = make_runtime_observation_id_list(lock.locked_track_ids);
        sample.subject_lock_lost = lock.locked_subject_lost;
        sample.detection_result_consumed = has_result;
        sample.detection_count = detections.size();
        if (drops.find(tick) == drops.end())
            session.record(sample);
    }
    return session;
}

void verify_exact(const Session& session, size_t recovered) {
    const auto report = session.run();
    require(report.rows == session.rows && report.exact_rows == session.rows && report.evaluable_rows == session.rows &&
                report.mismatch_rows == 0 && report.prev_check_failures == 0 && report.unrecoverable_gaps == 0 &&
                report.recovered_calls == recovered && report.resets == 1 && report.lock_restores == 1,
            "Expected exact replay through every row, first mismatch " +
                std::to_string(report.first_mismatch_sequence) + " " + report.first_mismatch_field);
}

void run_tests() {
    for (const auto mode : {TrackingMode::Presenter, TrackingMode::Group}) {
        for (const auto lock : {SubjectLockMode::Off, SubjectLockMode::AutoLockFirstSubject, SubjectLockMode::Manual}) {
            verify_exact(simulate(mode, lock), 0);
            verify_exact(simulate(mode, lock, {0, 4, reset_tick, 201}), 4);
        }
    }
    const auto gap = simulate(TrackingMode::Presenter, SubjectLockMode::AutoLockFirstSubject, {4, 5}).run();
    require(gap.unrecoverable_gaps == 1 && gap.exact_rows == 4 && gap.evaluable_rows == 4 && gap.mismatch_rows == 0,
            "Two lost calls make the remaining rows unevaluable");
    const auto lock_gap = simulate(TrackingMode::Presenter, SubjectLockMode::Manual, {lock_change_tick}).run();
    require(lock_gap.unrecoverable_gaps == 1 && lock_gap.exact_rows == lock_change_tick,
            "An unobserved external lock change prevents recovery");
    const auto truncated = simulate(TrackingMode::Presenter, SubjectLockMode::Off, {}, true).run();
    require(truncated.evaluable_rows == truncate_tick && truncated.exact_rows == truncate_tick &&
                truncated.truncated_rows == 2 && truncated.max_detections == 32,
            "Detection truncation persists through the end of the replay");
}

Session simulate_rules(bool recover_first_acquisition = false) {
    constexpr size_t restore_tick = 20;
    constexpr size_t tracker_reset_tick = 34;
    constexpr auto mode = TrackingMode::Presenter;
    constexpr auto lock_mode = SubjectLockMode::AutoLockFirstSubject;
    Session session;
    AutoFramingSettings settings;
    settings.tracking_mode = mode;
    settings.subject_lock_mode = lock_mode;
    const auto config = bytetrack_config_from_settings(settings);
    const AutoLockRules rules{true, config.track_high_thresh, config.new_track_thresh};
    ByteTrackTracker tracker;
    SubjectLockState lock;
    Call previous;
    for (size_t tick = 0; tick < 125; ++tick) {
        if (tick == restore_tick) {
            require(!lock.locked_track_ids.empty(), "T7 fixture must have motion history when the lock is restored");
            reset_subject_lock(lock);
        }
        if (tick == tracker_reset_tick) {
            tracker.reset();
            reset_subject_lock(lock);
        }

        RuntimeObservationSample sample;
        sample.source_width = 1920;
        sample.source_height = 1080;
        sample.observation_timestamp_ns = 4200000000000ULL + tick * 100000000ULL;
        set_runtime_observation_text(sample.subject_lock_mode, subject_lock_mode_to_string(lock_mode));
        auto& record = sample.identity;
        auto& call = record.call;
        record.pre_lock = capture_runtime_observation_lock(lock);
        const auto options = tracker_options_for_subject_lock(settings, lock);
        record.allow_new_tracks = options.allow_new_tracks;
        copy_ids(record.option_locked_ids, options.locked_track_ids);
        call.sequence = tick + 1;
        call.now_ns = sample.observation_timestamp_ns;
        call.tracking_mode = mode;
        call.lock_mode = lock_mode;
        call.reset_count = tick >= tracker_reset_tick ? 1 : 0;
        call.lock_external_change_count = tick >= restore_tick ? 1 : 0;
        call.auto_release_ms = config.locked_recently_lost_recovery_ms;
        const bool update = tick % 4 != 3;
        call.kind = update ? Kind::Update : Kind::Predict;
        std::vector<Detection> detections;
        tracker.set_config(config);
        std::vector<PersonTrack> returned;
        SubjectLockRelease release;
        SubjectLockAcquisition acquisition;
        if (update) {
            if (tick < 65) {
                const size_t first_motion = tick < 5 ? 0 : std::min(tick - 4, size_t{10});
                const size_t second_motion = tick < 50 ? 0 : tick - 50;
                const float x = 100.0f + 16.0f * static_cast<float>(first_motion + second_motion);
                detections.push_back({{x, 100, 200, 400}, 0.9f, 0});
            }
            call.capture_ns = call.now_ns;
            returned = tracker.update_at(detections, call.capture_ns, call.now_ns, options);
            release = reconcile_subject_lock_after_tracker_update(settings, detections, lock, returned, call.now_ns,
                                                                  call.auto_release_ms, rules, &acquisition);
        } else {
            returned = tracker.predict(call.now_ns, options);
            release = reconcile_subject_lock_after_tracker_prediction(settings, lock, returned, call.now_ns,
                                                                      call.auto_release_ms, rules, &acquisition);
        }
        if (tick == restore_tick)
            require(lock.locked_track_ids.empty(), "T7 restored lock must wait for fresh movement");

        session.lock_events.lock_acquisitions += acquisition.acquired;
        session.lock_events.lock_releases_missing += release.reason == SubjectLockReleaseReason::Missing;
        session.lock_events.lock_releases_scenery += release.reason == SubjectLockReleaseReason::Scenery;
        session.lock_events.lock_releases_weak += release.reason == SubjectLockReleaseReason::Weak;
        session.lock_events.lock_releases_larger += release.reason == SubjectLockReleaseReason::Larger;

        call.config = tracker.config();
        call.detections.capture(detections);
        const auto debug = tracker.debug_tracks();
        record.tracks.capture(debug);
        copy_ids(record.returned_ids, track_ids(returned));
        record.lock = capture_runtime_observation_lock(lock);
        record.released = release.released;
        record.release_lost_ms = release.lost_ms;
        copy_ids(record.released_ids, release.released_ids);
        record.diagnostics = tracker.diagnostics();
        const auto* presenter = select_presenter_track(returned);
        record.presenter_track_id = presenter ? presenter->id : -1;
        record.previous_call = previous;
        previous = call;

        sample.presenter_state = make_presenter_state(returned, mode, PoseFramingMode::Off, nullptr);
        sample.presenter_track_id = record.presenter_track_id;
        if (presenter)
            sample.presenter_box = presenter->box;
        sample.active_track_count = returned.size();
        sample.lost_track_count = tracker.lost_track_count();
        for (const auto& active : returned)
            add_runtime_observation_id(sample.active_track_ids, active.id);
        for (const auto& lost : debug)
            if (lost.state == TrackState::Lost)
                add_runtime_observation_id(sample.lost_track_ids, lost.id);
        sample.locked_track_ids = make_runtime_observation_id_list(lock.locked_track_ids);
        sample.subject_lock_lost = lock.locked_subject_lost;
        sample.detection_result_consumed = update;
        sample.detection_count = detections.size();
        if (recover_first_acquisition && acquisition.acquired && session.lock_events.lock_acquisitions == 1)
            continue;
        session.record(sample);
    }
    return session;
}

Report replay_with_options(const Session& session, const Options& options, std::ostream& output) {
    std::istringstream live(session.live.str());
    std::istringstream presenter(session.presenter.str());
    std::istringstream identity(session.identity.str());
    return replay(live, presenter, identity, output, options);
}

void run_rules_tests() {
    const auto session = simulate_rules(true);
    Options options;
    options.auto_lock_rules = true;
    std::ostringstream exact_output;
    const auto exact = replay_with_options(session, options, exact_output);
    require(exact.rows == session.rows && exact.evaluable_rows == session.rows && exact.exact_rows == session.rows &&
                exact.mismatch_rows == 0 && exact.prev_check_failures == 0 && exact.resets == 1 &&
                exact.lock_restores == 1,
            "T7 rules replay mismatch at row " + std::to_string(exact.first_mismatch_sequence) + " " +
                exact.first_mismatch_field);
    require(exact.recovered_calls == 1 && session.lock_events.lock_acquisitions > 1 &&
                session.lock_events.lock_releases_missing > 0,
            "T7 fixture must exercise a recovered acquisition, a row acquisition, and a release");
    require(exact.lock_acquisitions == session.lock_events.lock_acquisitions &&
                exact.lock_releases_missing == session.lock_events.lock_releases_missing &&
                exact.lock_releases_scenery == session.lock_events.lock_releases_scenery &&
                exact.lock_releases_weak == session.lock_events.lock_releases_weak &&
                exact.lock_releases_larger == session.lock_events.lock_releases_larger,
            "T7 replay lock event counts differ from the simulation");

    const auto exact_csv_text = exact_output.str();
    const auto exact_header_end = exact_csv_text.find('\n');
    require(exact_header_end != std::string::npos, "T7 rules replay must emit a CSV header");
    std::istringstream exact_rows(exact_csv_text);
    CsvReader exact_csv(exact_rows, exact_csv_text.substr(0, exact_header_end));
    size_t row_acquisitions = 0;
    while (exact_csv.next()) {
        const bool acquired = exact_csv.number<bool>("lock_acquired");
        require(acquired == !exact_csv.text("lock_acquired_ids").empty(), "T7 acquisition flag disagrees with IDs");
        require((exact_csv.text("lock_release_reason") == "none") == !exact_csv.number<bool>("lock_released"),
                "T7 release flag disagrees with the reason");
        row_acquisitions += acquired;
    }
    require(row_acquisitions + 1 == exact.lock_acquisitions, "T7 recovered acquisition must appear only in the report");
    require(session.run().mismatch_rows > 0, "T7 legacy replay unexpectedly matched the rules recording");

    options.lock_mode = SubjectLockMode::Off;
    std::ostringstream override_output;
    const auto overridden = replay_with_options(session, options, override_output);
    require(overridden.rows == session.rows && overridden.mismatch_rows > 0,
            "T7 Off override did not change the recorded auto-lock");
    const auto csv_text = override_output.str();
    const auto header_end = csv_text.find('\n');
    require(header_end != std::string::npos, "T7 override must emit a CSV header");
    std::istringstream replay_rows(csv_text);
    CsvReader csv(replay_rows, csv_text.substr(0, header_end));
    size_t rows = 0;
    while (csv.next()) {
        require(csv.text("lock_mode") == "off" && csv.text("lock_ids").empty(),
                "T7 Off override wrote a row with an active lock");
        ++rows;
    }
    require(rows == session.rows, "T7 Off override omitted rows");
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--write-session") {
            simulate(TrackingMode::Presenter, SubjectLockMode::AutoLockFirstSubject, {4, reset_tick}).write(argv[2]);
        } else if (argc == 3 && std::string_view(argv[1]) == "--write-rules-session") {
            simulate_rules().write(argv[2]);
        } else {
            require(argc == 1, "Usage: identity_replay_tests [--write-session DIR | --write-rules-session DIR]");
            run_tests();
            run_rules_tests();
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
