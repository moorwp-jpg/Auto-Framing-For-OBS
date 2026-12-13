// Include the frozen code first to keep its unqualified helper calls independent.
#include "subject_lock_reference.hpp"
#include "subject_lock.hpp"

#include <array>
#include <cstring>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>

using namespace autoframing;
namespace reference = autoframing::subject_lock_reference;
namespace {
void require(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}
PersonTrack track(int id, float confidence = 0.8f) {
    PersonTrack t;
    t.id = id;
    t.box = {float(id * 7), 20, 100, 200};
    t.confidence = confidence;
    return t;
}
SubjectLockRelease tick(bool update, const AutoFramingSettings& settings, SubjectLockState& state,
                        std::vector<PersonTrack>& tracks, uint64_t ms, uint32_t window = 2200) {
    return update ? reconcile_subject_lock_after_tracker_update(settings, {}, state, tracks, ms * 1000000ULL, window)
                  : reconcile_subject_lock_after_tracker_prediction(settings, state, tracks, ms * 1000000ULL, window);
}
void unit_tests() {
    for (bool update : {false, true}) {
        for (auto mode : {TrackingMode::Presenter, TrackingMode::Group}) {
            AutoFramingSettings settings;
            settings.subject_lock_mode = SubjectLockMode::AutoLockFirstSubject;
            settings.tracking_mode = mode;
            SubjectLockState state;
            std::vector<PersonTrack> tracks{track(1), track(2, 0.95f)};
            require(!tick(update, settings, state, tracks, 1).released, "first lock releases");
            const std::vector<int> ids = mode == TrackingMode::Presenter ? std::vector<int>{2} : std::vector<int>{1, 2};
            require(state.locked_track_ids == ids && state.lost_since_ns == 0, "first presenter/group lock");
            require(!tracker_options_for_subject_lock(settings, state).allow_new_tracks, "locked tracker options");
            tracks.clear();
            tick(update, settings, state, tracks, 10000);
            require(state.lost_since_ns == 10000000000ULL, "timer starts at loss, not creation");
            require(!tick(update, settings, state, tracks, 12199).released, "short loss releases");
            tracks = {track(2)};
            tick(update, settings, state, tracks, 12200);
            require(!state.locked_subject_lost && state.lost_since_ns == 0, "recovery resets timer");
            tracks.clear();
            tick(update, settings, state, tracks, 13000);
            require(!tick(update, settings, state, tracks, 15200).released, "exact window releases");
            tracks = {track(8)};
            state.ignored_detection_count = 7;
            const auto release = tick(update, settings, state, tracks, 15201);
            require(release.released && release.lost_ms == 2201 && release.released_ids == ids, "release report");
            require(state.locked_track_ids.empty() && !state.locked_subject_lost &&
                        state.ignored_detection_count == 0 && state.lost_since_ns == 0 &&
                        !state.auto_lock_suppressed_until_empty,
                    "release clears state and arms auto");
            require(tracks.size() == 1 && tracks[0].id == 8,
                    "release returns unfiltered tracks without same-tick relock");
            require(tracker_options_for_subject_lock(settings, state).allow_new_tracks, "release permits new tracks");
            tracks = {track(3), track(4, 0.99f)};
            require(!tick(update, settings, state, tracks, 15202).released, "release repeats");
            require(state.locked_track_ids ==
                        (mode == TrackingMode::Presenter ? std::vector<int>{4} : std::vector<int>{3, 4}),
                    "next tick re-locks presenter/group");
            // Two short losses separated by recovery must not accumulate.
            tracks.clear();
            tick(update, settings, state, tracks, 16000);
            tick(update, settings, state, tracks, 18000);
            tracks = {track(4)};
            tick(update, settings, state, tracks, 18001);
            tracks.clear();
            tick(update, settings, state, tracks, 19000);
            require(!tick(update, settings, state, tracks, 21000).released, "separate losses accumulated");
            // Shared helper is also used by both buttons and both filter reset sites.
            reset_subject_lock(state, {9});
            require(state.lost_since_ns == 0 && !state.locked_subject_lost && !state.auto_lock_suppressed_until_empty,
                    "Lock Current Subject timer reset");
            tick(update, settings, state, tracks, 22000);
            reset_subject_lock(state, {}, true);
            require(state.lost_since_ns == 0 && state.locked_track_ids.empty() &&
                        state.auto_lock_suppressed_until_empty,
                    "Unlock Subject timer reset and suppression");
            tracks = {track(9)};
            tick(update, settings, state, tracks, 22001);
            require(state.locked_track_ids.empty(), "unlock immediately relocks");
            tracks.clear();
            tick(update, settings, state, tracks, 22002);
            tracks = {track(9)};
            tick(update, settings, state, tracks, 22003);
            require(state.locked_track_ids == std::vector<int>{9}, "unlock re-arms after empty");
            settings.subject_lock_mode = SubjectLockMode::Manual;
            tracks.clear();
            tick(update, settings, state, tracks, 23000);
            require(!tick(update, settings, state, tracks, 1000000000).released &&
                        state.locked_track_ids == std::vector<int>{9},
                    "manual loss must never release");
            settings.subject_lock_mode = SubjectLockMode::Off;
            tracks = {track(7)};
            require(!tick(update, settings, state, tracks, 1000000001).released && tracks[0].id == 7 &&
                        state.locked_track_ids.empty() && state.lost_since_ns == 0,
                    "Off unchanged");
        }
    }
    std::cout << "P1 PASS: first lock; short loss/recovery; exact/+1 ms boundary; clear/rearm; next-tick "
                 "presenter/group relock; "
                 "Manual; Off; button resets; separated losses; single report; update and prediction paths\n";
}
bool same_float(float a, float b) {
    uint32_t aa, bb;
    std::memcpy(&aa, &a, sizeof(a));
    std::memcpy(&bb, &b, sizeof(b));
    return aa == bb;
}
bool same_tracks(const std::vector<PersonTrack>& a, const std::vector<PersonTrack>& b) {
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const auto& x = a[i];
        const auto& y = b[i];
        if (x.id != y.id || !same_float(x.box.x, y.box.x) || !same_float(x.box.y, y.box.y) ||
            !same_float(x.box.width, y.box.width) || !same_float(x.box.height, y.box.height) ||
            !same_float(x.confidence, y.confidence) || x.last_seen_ns != y.last_seen_ns ||
            x.missed_frames != y.missed_frames || x.occlusion_hold != y.occlusion_hold ||
            x.occlusion_hold_age_ms != y.occlusion_hold_age_ms || x.low_confidence_update != y.low_confidence_update ||
            x.state != y.state)
            return false;
    }
    return true;
}
void equal_state(const SubjectLockState& a, const reference::SubjectLockState& b) {
    require(a.locked_track_ids == b.locked_track_ids && a.locked_subject_lost == b.locked_subject_lost &&
                a.ignored_detection_count == b.ignored_detection_count &&
                a.auto_lock_suppressed_until_empty == b.auto_lock_suppressed_until_empty,
            "P2 original state differs");
}
struct Counts {
    uint64_t locks = 0, losses = 0, recoveries = 0, releases = 0, relocks = 0, manual_long = 0, group_releases = 0;
};
void differential_tests() {
    Counts counts;
    uint64_t ticks = 0;
    for (bool enabled : {false, true}) {
        for (uint32_t seed : {17u, 83u, 441u, 9021u, 65537u}) {
            std::mt19937 random(seed);
            auto unit = [&] { return float(random() % 10001) / 10000.0f; };
            for (int episode = 0; episode < 100; ++episode) {
                SubjectLockState state;
                reference::SubjectLockState old;
                AutoFramingSettings settings;
                settings.subject_lock_mode = static_cast<SubjectLockMode>(random() % 3);
                settings.tracking_mode = (random() % 2) ? TrackingMode::Presenter : TrackingMode::Group;
                uint64_t now = 1000000000ULL, expected_lost_since = 0;
                bool released_before = false;
                for (int n = 0; n < 240; ++n) {
                    now += uint64_t(random() % 401) * 1000000ULL;
                    if (random() % 401 == 0)
                        settings.subject_lock_mode = static_cast<SubjectLockMode>(random() % 3);
                    if (random() % 151 == 0)
                        settings.tracking_mode = (random() % 2) ? TrackingMode::Presenter : TrackingMode::Group;
                    std::vector<PersonTrack> input;
                    if (n % 90 < 25 || n % 90 >= 65) {
                        const int size = 1 + int(random() % 4);
                        for (int i = 0; i < size; ++i) {
                            auto t = track(i + 1, unit());
                            t.box = {unit() * 1800, unit() * 900, unit() * 500, unit() * 700};
                            t.last_seen_ns = now;
                            t.missed_frames = random() % 5;
                            t.occlusion_hold = random() % 2;
                            t.occlusion_hold_age_ms = random() % 1000;
                            t.low_confidence_update = random() % 2;
                            t.state = static_cast<TrackState>(random() % 4);
                            input.push_back(t);
                        }
                    } else if (random() % 20 == 0)
                        input = {track(10 + int(random() % 10), unit())};
                    std::vector<Detection> detections;
                    for (unsigned d = 0, ds = random() % 5; d < ds; ++d) {
                        Detection detection;
                        detection.box = {unit() * 1800, unit() * 900, unit() * 500, unit() * 700};
                        detection.confidence = unit();
                        detections.push_back(detection);
                    }
                    const unsigned event = random() % 201;
                    if (event == 0) {
                        if (settings.subject_lock_mode == SubjectLockMode::Off)
                            settings.subject_lock_mode = SubjectLockMode::Manual;
                        old.locked_track_ids = reference::lock_ids_for_tracks(input, settings.tracking_mode);
                        old.locked_subject_lost = false;
                        old.ignored_detection_count = 0;
                        old.auto_lock_suppressed_until_empty = false;
                        reset_subject_lock(state, lock_ids_for_tracks(input, settings.tracking_mode));
                        expected_lost_since = 0;
                    } else if (event == 1) {
                        old = {};
                        old.auto_lock_suppressed_until_empty =
                            settings.subject_lock_mode == SubjectLockMode::AutoLockFirstSubject;
                        reset_subject_lock(state, {}, old.auto_lock_suppressed_until_empty);
                        expected_lost_since = 0;
                    }
                    equal_state(state, old);
                    const auto before = old;
                    const auto opts = tracker_options_for_subject_lock(settings, state);
                    const auto refopts = reference::tracker_options_for_subject_lock(settings, old);
                    require(opts.allow_new_tracks == refopts.allow_new_tracks &&
                                opts.locked_track_ids == refopts.locked_track_ids,
                            "P2 tracker options differ");
                    auto actual = input, expected = input;
                    const bool update = random() % 2;
                    if (update)
                        reference::reconcile_subject_lock_after_tracker_update(settings, detections, old, expected);
                    else
                        reference::reconcile_subject_lock_after_tracker_prediction(settings, old, expected);
                    const auto released = update ? reconcile_subject_lock_after_tracker_update(
                                                       settings, detections, state, actual, now,
                                                       enabled ? 2200 : std::numeric_limits<uint32_t>::max())
                                                 : reconcile_subject_lock_after_tracker_prediction(
                                                       settings, state, actual, now,
                                                       enabled ? 2200 : std::numeric_limits<uint32_t>::max());
                    if (old.locked_track_ids.empty() || !old.locked_subject_lost)
                        expected_lost_since = 0;
                    else if (!expected_lost_since)
                        expected_lost_since = now;
                    const bool should_release = enabled &&
                                                settings.subject_lock_mode == SubjectLockMode::AutoLockFirstSubject &&
                                                !old.locked_track_ids.empty() && old.locked_subject_lost &&
                                                now - expected_lost_since > 2200000000ULL;
                    require(released.released == should_release, "P2 release did not occur at first eligible tick");
                    if (enabled) {
                        if (before.locked_track_ids.empty() && !old.locked_track_ids.empty() &&
                            settings.subject_lock_mode == SubjectLockMode::AutoLockFirstSubject) {
                            ++counts.locks;
                            if (released_before)
                                ++counts.relocks;
                        }
                        if (!before.locked_subject_lost && old.locked_subject_lost)
                            ++counts.losses;
                        if (before.locked_subject_lost && !old.locked_subject_lost && !old.locked_track_ids.empty())
                            ++counts.recoveries;
                        if (settings.subject_lock_mode == SubjectLockMode::Manual && old.locked_subject_lost &&
                            now - expected_lost_since > 2200000000ULL)
                            ++counts.manual_long;
                    }
                    if (should_release) {
                        ++counts.releases;
                        if (settings.tracking_mode == TrackingMode::Group)
                            ++counts.group_releases;
                        require(released.released_ids == old.locked_track_ids &&
                                    released.lost_ms == (now - expected_lost_since) / 1000000ULL,
                                "P2 release report differs");
                        // Independent oracle starts with frozen behavior, then applies only the specified release.
                        old = {};
                        expected = input;
                        expected_lost_since = 0;
                        released_before = true;
                    }
                    equal_state(state, old);
                    require(same_tracks(actual, expected), "P2 returned tracks differ");
                    require(state.lost_since_ns == expected_lost_since, "P2 timer differs");
                    ++ticks;
                }
            }
        }
    }
    require(counts.locks && counts.losses && counts.recoveries && counts.releases && counts.relocks &&
                counts.manual_long && counts.group_releases,
            "P2 coverage count is zero");
    std::cout << "P2 PASS ticks=" << ticks << " disabled_ticks=120000 enabled_ticks=120000 differences=0 seeds=5"
              << " auto_locks=" << counts.locks << " losses=" << counts.losses
              << " recoveries_before_release=" << counts.recoveries << " releases=" << counts.releases
              << " relocks_after_release=" << counts.relocks << " manual_loss_ticks_past_2200=" << counts.manual_long
              << " group_releases=" << counts.group_releases << '\n';
}

constexpr AutoLockRules rules{true, 0.45f, 0.55f};

PersonTrack at_x(int id, float x, float confidence = 0.8f) {
    auto result = track(id, confidence);
    result.box.x = x;
    return result;
}

Detection detection_at(float x, float confidence) { return {{x, 20, 100, 200}, confidence, 0}; }

struct RuleSession {
    AutoFramingSettings settings;
    SubjectLockState state;
    std::vector<PersonTrack> returned;

    RuleSession() {
        settings.subject_lock_mode = SubjectLockMode::AutoLockFirstSubject;
        settings.tracking_mode = TrackingMode::Presenter;
    }

    SubjectLockRelease update(uint64_t ms, std::vector<PersonTrack> input,
                              const std::vector<Detection>& detections = {}) {
        returned = std::move(input);
        return reconcile_subject_lock_after_tracker_update(settings, detections, state, returned, ms * 1000000ULL, 2200,
                                                           rules);
    }

    SubjectLockRelease predict(uint64_t ms, std::vector<PersonTrack> input) {
        returned = std::move(input);
        return reconcile_subject_lock_after_tracker_prediction(settings, state, returned, ms * 1000000ULL, 2200, rules);
    }

    void acquire() {
        update(100, {at_x(1, 100)});
        update(200, {at_x(1, 130)});
        require(state.locked_track_ids == std::vector<int>{1}, "Fixture must acquire a moving track");
    }
};

void rule_movement_tests() {
    RuleSession session;
    session.predict(50, {at_x(1, 70)});
    require(session.state.locked_track_ids.empty(), "T1 prediction acquired a lock");
    for (uint64_t ms = 100; ms <= 5100; ms += 100) {
        const std::vector<PersonTrack> input{at_x(1, ms == 100 ? 100.0f : 125.0f), at_x(2, 400)};
        session.update(ms, input);
        require(session.state.locked_track_ids.empty() && same_tracks(session.returned, input),
                "T1 anchor overlap of at least 0.6 must leave both tracks unfiltered");
    }
    session.update(5200, {at_x(1, 126, 0.45f), at_x(2, 400)});
    require(session.state.locked_track_ids == std::vector<int>{1} && session.returned.size() == 1 &&
                session.returned[0].id == 1,
            "T1 moving firm track must lock on the update that crosses the threshold");

    RuleSession stale;
    reset_subject_lock(stale.state, {9});
    stale.update(100, {at_x(1, 100)});
    stale.update(200, {at_x(1, 130)});
    require(stale.update(2301, {at_x(1, 130)}).released, "T1 fixture must release the absent lock");
    stale.predict(2302, {at_x(1, 130)});
    require(stale.state.locked_track_ids.empty(), "T1 prediction acquired a recently moving track");
    stale.update(3201, {at_x(1, 130)});
    require(stale.state.locked_track_ids.empty(), "T1 movement older than three seconds allowed a lock");
}

void rule_firm_tests() {
    auto low_update = at_x(1, 150);
    low_update.low_confidence_update = true;
    auto missed = at_x(1, 150);
    missed.missed_frames = 1;
    for (const auto& unfirm : {low_update, missed, at_x(1, 150, 0.449f)}) {
        RuleSession session;
        session.update(100, {at_x(1, 100)});
        session.update(200, {unfirm});
        require(session.state.locked_track_ids.empty(), "T2 an unfirm track acquired a lock");
        session.update(300, {at_x(1, 100, 0.45f)});
        require(session.state.locked_track_ids.empty(), "T2 an unfirm observation moved the anchor");
        session.update(400, {at_x(1, 130, 0.45f)});
        require(session.state.locked_track_ids == std::vector<int>{1}, "T2 firm movement at 0.45 must acquire");
    }
}

void rule_weak_release_tests() {
    RuleSession session;
    session.acquire();
    const auto weak = at_x(1, 130, 0.4f);
    require(!session.update(1199, {weak}, {detection_at(500, 0.55f)}).released,
            "T3 released a lock with only 999 ms without a firm match");
    require(!session.update(1200, {weak}, {detection_at(500, 0.54f)}).released,
            "T3 a detection below the strong threshold released the lock");
    require(!session.update(1201, {weak}, {detection_at(200, 0.55f)}).released,
            "T3 a strong detection overlapping the locked box released the lock");
    const auto released = session.update(1202, {weak, at_x(2, 500)}, {detection_at(500, 0.55f)});
    require(released.released && released.lost_ms == 1002 && released.released_ids == std::vector<int>{1},
            "T3 an unrelated strong detection must release a weak lock and report the ID");
    require(session.returned.size() == 2 &&
                tracker_options_for_subject_lock(session.settings, session.state).allow_new_tracks,
            "T3 release must return unfiltered tracks and permit new tracks");

    RuleSession boundary;
    boundary.acquire();
    const auto exact = boundary.update(1200, {weak}, {detection_at(500, 0.55f)});
    require(exact.released && exact.lost_ms == 1000, "T3 must release at exactly one second without a firm match");
}

void rule_scenery_tests() {
    const auto spot = detection_at(400, 0.45f);
    RuleSession session;
    session.acquire();
    session.update(300, {at_x(1, 130)}, {spot});
    session.update(1300, {at_x(1, 130)}, {spot});
    require(!session.update(2300, {at_x(1, 130, 0.4f)}, {detection_at(400, 0.55f)}).released,
            "T4 a strong detection on remembered scenery released a weak lock");
    const auto release = session.update(2301, {at_x(1, 420)});
    require(release.released && release.released_ids == std::vector<int>{1}, "T4 a lock on scenery must release");

    RuleSession gap;
    gap.acquire();
    gap.update(300, {at_x(1, 130)}, {spot});
    gap.update(1801, {at_x(1, 130)}, {spot});
    require(!gap.update(1802, {at_x(1, 400)}).released, "T4 a scenery gap over 1.5 s must restart presence");
    gap.update(2801, {at_x(1, 130)}, {spot});
    require(gap.update(2802, {at_x(1, 400)}).released, "T4 scenery must qualify again after a full second");

    RuleSession weak;
    weak.acquire();
    weak.update(300, {at_x(1, 130, 0.4f)}, {spot});
    weak.update(1300, {at_x(1, 130, 0.4f)}, {spot});
    require(!weak.update(1301, {at_x(1, 400)}).released, "T4 scenery cannot be marked while the lock is weak");
}

void rule_memory_tests() {
    enum class Release { Lost, Weak, Scenery };
    for (const auto kind : {Release::Lost, Release::Weak, Release::Scenery}) {
        RuleSession session;
        session.acquire();
        const auto spot = detection_at(400, 0.45f);
        session.update(300, {at_x(1, 130)}, {spot});
        session.update(1300, {at_x(1, 130)}, {spot});
        SubjectLockRelease release;
        uint64_t time = 2300;
        float x = 130.0f;
        if (kind == Release::Lost) {
            session.predict(1301, {});
            require(!session.predict(3501, {}).released, "T5 loss must wait strictly past 2.2 seconds");
            time = 3502;
            release = session.predict(time, {});
        } else if (kind == Release::Weak) {
            release = session.update(time, {at_x(1, x, 0.4f)}, {detection_at(600, 0.55f)});
        } else {
            x = 400.0f;
            release = session.update(time, {at_x(1, x)});
        }
        require(release.released && session.state.locked_track_ids.empty(), "T5 automatic release fixture failed");
        require(session.state.track_motion.size() == 1 && !session.state.spots.empty(),
                "T5 automatic release discarded track or spot memory");
        if (kind != Release::Scenery) {
            session.update(time + 1, {at_x(1, x + (kind == Release::Lost ? 30.0f : 0.0f))});
            require(session.state.locked_track_ids == std::vector<int>{1},
                    "T5 track motion was unavailable after automatic release");
        }
        reset_subject_lock(session.state, {7});
        require(session.state.locked_track_ids == std::vector<int>{7} && session.state.track_motion.empty() &&
                    session.state.spots.empty(),
                "T5 explicit lock must clear rule memory");
    }

    RuleSession session;
    session.acquire();
    session.update(300, {at_x(1, 130)}, {detection_at(400, 0.45f)});
    reset_subject_lock(session.state, {}, true);
    require(session.state.auto_lock_suppressed_until_empty && session.state.track_motion.empty() &&
                session.state.spots.empty(),
            "T5 explicit unlock must clear rule memory");
    session.update(400, {});
    session.update(500, {at_x(1, 100)}, {detection_at(400, 0.45f)});
    session.settings.subject_lock_mode = SubjectLockMode::Off;
    session.update(501, {at_x(1, 100)});
    require(session.state.track_motion.empty() && session.state.spots.empty(), "T5 Off must clear rule memory");

    RuleSession bounded;
    std::vector<PersonTrack> tracks;
    std::vector<Detection> detections;
    for (int i = 0; i < 65; ++i) {
        const float x = static_cast<float>(i * 110);
        tracks.push_back(at_x(i + 1, x));
        detections.push_back(detection_at(x, 0.45f));
    }
    bounded.update(100, tracks, detections);
    require(bounded.state.track_motion.size() == 32 && bounded.state.spots.size() == 64,
            "T5 memory must be bounded at 32 tracks and 64 spots");
    bounded.update(10100, {});
    require(bounded.state.track_motion.size() == 32 && bounded.state.spots.size() == 64,
            "T5 memory must survive exactly ten seconds unseen");
    bounded.update(10101, {});
    require(bounded.state.track_motion.empty() && bounded.state.spots.empty(),
            "T5 memory must forget entries after more than ten seconds unseen");
}

void rule_mode_parity_tests() {
    // Reuse the frozen differential's seeds, inputs and events without altering that test.
    uint64_t compared = 0;
    for (uint32_t window : {uint32_t{2200}, std::numeric_limits<uint32_t>::max()}) {
        for (uint32_t seed : {17u, 83u, 441u, 9021u, 65537u}) {
            std::mt19937 random(seed);
            auto unit = [&] { return float(random() % 10001) / 10000.0f; };
            for (int episode = 0; episode < 100; ++episode) {
                SubjectLockState state;
                AutoFramingSettings settings;
                settings.subject_lock_mode = static_cast<SubjectLockMode>(random() % 3);
                settings.tracking_mode = (random() % 2) ? TrackingMode::Presenter : TrackingMode::Group;
                uint64_t now = 1000000000ULL;
                for (int n = 0; n < 240; ++n) {
                    now += uint64_t(random() % 401) * 1000000ULL;
                    if (random() % 401 == 0)
                        settings.subject_lock_mode = static_cast<SubjectLockMode>(random() % 3);
                    if (random() % 151 == 0)
                        settings.tracking_mode = (random() % 2) ? TrackingMode::Presenter : TrackingMode::Group;
                    std::vector<PersonTrack> input;
                    if (n % 90 < 25 || n % 90 >= 65) {
                        const int size = 1 + int(random() % 4);
                        for (int i = 0; i < size; ++i) {
                            auto t = track(i + 1, unit());
                            t.box = {unit() * 1800, unit() * 900, unit() * 500, unit() * 700};
                            t.last_seen_ns = now;
                            t.missed_frames = random() % 5;
                            t.occlusion_hold = random() % 2;
                            t.occlusion_hold_age_ms = random() % 1000;
                            t.low_confidence_update = random() % 2;
                            t.state = static_cast<TrackState>(random() % 4);
                            input.push_back(t);
                        }
                    } else if (random() % 20 == 0)
                        input = {track(10 + int(random() % 10), unit())};
                    std::vector<Detection> detections;
                    for (unsigned d = 0, ds = random() % 5; d < ds; ++d) {
                        Detection detection;
                        detection.box = {unit() * 1800, unit() * 900, unit() * 500, unit() * 700};
                        detection.confidence = unit();
                        detections.push_back(detection);
                    }
                    const unsigned event = random() % 201;

                    if (event == 0) {
                        if (settings.subject_lock_mode == SubjectLockMode::Off)
                            settings.subject_lock_mode = SubjectLockMode::Manual;
                        reset_subject_lock(state, lock_ids_for_tracks(input, settings.tracking_mode));
                    } else if (event == 1) {
                        reset_subject_lock(state, {},
                                           settings.subject_lock_mode == SubjectLockMode::AutoLockFirstSubject);
                    }
                    auto with_rules = state;
                    auto baseline_tracks = input;
                    auto rules_tracks = input;
                    const bool update = random() % 2;
                    const auto apply = [&](SubjectLockState& selected, std::vector<PersonTrack>& tracks,
                                           const AutoLockRules& options) {
                        if (update)
                            return reconcile_subject_lock_after_tracker_update(settings, detections, selected, tracks,
                                                                               now, window, options);
                        return reconcile_subject_lock_after_tracker_prediction(settings, selected, tracks, now, window,
                                                                               options);
                    };
                    const auto baseline = apply(state, baseline_tracks, {});
                    if (settings.subject_lock_mode == SubjectLockMode::AutoLockFirstSubject)
                        continue;
                    const auto enabled = apply(with_rules, rules_tracks, rules);
                    require(same_tracks(baseline_tracks, rules_tracks), "T6 Off or Manual changed returned tracks");
                    require(baseline.released == enabled.released && baseline.lost_ms == enabled.lost_ms &&
                                baseline.released_ids == enabled.released_ids,
                            "T6 Off or Manual changed release results");
                    require(state.locked_track_ids == with_rules.locked_track_ids &&
                                state.locked_subject_lost == with_rules.locked_subject_lost &&
                                state.ignored_detection_count == with_rules.ignored_detection_count &&
                                state.auto_lock_suppressed_until_empty == with_rules.auto_lock_suppressed_until_empty &&
                                state.lost_since_ns == with_rules.lost_since_ns &&
                                state.locked_since_ns == with_rules.locked_since_ns &&
                                with_rules.track_motion.empty() && with_rules.spots.empty(),
                            "T6 Off or Manual changed the lock state");
                    ++compared;
                }
            }
        }
    }
    require(compared > 0, "T6 did not compare any Off or Manual ticks");
    std::cout << "T6 PASS: " << compared << " Off/Manual ticks with zero differences\n";
}

} // namespace
int main() {
    try {
        unit_tests();
        differential_tests();
        rule_movement_tests();
        rule_firm_tests();
        rule_weak_release_tests();
        rule_scenery_tests();
        rule_memory_tests();
        rule_mode_parity_tests();
        std::cout << "T1-T5 PASS: movement, firmness, release, scenery and memory\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
