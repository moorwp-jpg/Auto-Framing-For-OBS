// Include the frozen implementation first so its unqualified calls resolve within reference.
#include "crop_controller_reference.hpp"
#include "crop_controller.hpp"
#include "pose_anchor_reference.hpp"
#include "presenter_state.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <type_traits>
#include <vector>

using namespace autoframing;

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

bool same(float a, float b) {
    uint32_t aa = 0, bb = 0;
    static_assert(sizeof(a) == sizeof(aa));
    std::memcpy(&aa, &a, sizeof(a));
    std::memcpy(&bb, &b, sizeof(b));
    return aa == bb;
}

bool same(Rect a, Rect b) {
    return same(a.x, b.x) && same(a.y, b.y) && same(a.width, b.width) && same(a.height, b.height);
}

PersonTrack track(int id, Rect box, float confidence = 0.9f) {
    PersonTrack t;
    t.id = id;
    t.box = box;
    t.confidence = confidence;
    return t;
}

void selection_tests() {
    require(select_presenter_track({}) == nullptr, "empty selection");
    std::vector<PersonTrack> tracks{track(9, {0, 0, 10, 10})};
    require(select_presenter_track(tracks) == &tracks[0], "single selection");
    tracks.push_back(track(8, {100, 100, 10, 10}, 1.0f));
    require(select_presenter_track(tracks) == &tracks[1], "strictly greater confidence");
    tracks.push_back(track(7, {-100, -100, 10, 10}, 1.0f));
    require(select_presenter_track(tracks) == &tracks[1], "exact tie keeps first");
    tracks = {track(1, {0, 0, 1, 1}, 0.9f), track(2, {0, 0, 600, 500}, 0.5f)};
    require(select_presenter_track(tracks) == &tracks[1], "confidence/area tradeoff");
    require(same(presenter_track_score(tracks[1]), 0.5f * 0.65f + 300000.0f * 0.000001f), "score weights");
    tracks = {track(3, {20, 30, -10, 100}, 1.0f), track(4, {0, 0, 0, 0}, 1.0f)};
    require(select_presenter_track(tracks) == &tracks[0], "invalid boxes still compete, zero area tie");
    tracks.push_back(track(5, {0, 0, 1, 1}, 1.0f));
    require(select_presenter_track(tracks) == &tracks[2], "valid area beats invalid area");
}

void state_tests() {
    static_assert(std::is_trivially_copyable_v<PresenterState>);
    const std::vector<PersonTrack> tracks{track(1, {10, 20, 100, 200}), track(2, {500, 70, 50, 100})};
    PoseFramingAnchor anchor;
    anchor.valid = true;
    anchor.anchor_x = 123;
    anchor.estimated_head_top = 45;
    anchor.method = PoseAnchorMethod::FaceOnly;
    anchor.timestamp_ns = 998;
    for (bool empty : {false, true}) {
        for (bool invalid_box : {false, true}) {
            auto input = empty ? std::vector<PersonTrack>{} : tracks;
            if (invalid_box) {
                input = empty ? std::vector<PersonTrack>{} : std::vector<PersonTrack>{track(8, {0, 0, 0, 100})};
            }
            for (auto mode : {TrackingMode::Presenter, TrackingMode::Group}) {
                for (auto pose : {PoseFramingMode::Off, PoseFramingMode::Auto}) {
                    for (int offered = 0; offered < 3; ++offered) {
                        anchor.valid = offered == 2;
                        const auto* ptr = offered == 0 ? nullptr : &anchor;
                        const auto state = make_presenter_state(input, mode, pose, ptr);
                        require(state.kind == (empty                         ? PresenterSubjectKind::None
                                               : mode == TrackingMode::Group ? PresenterSubjectKind::Group
                                                                             : PresenterSubjectKind::SingleTrack),
                                "state kind");
                        require(state.track_id == (!empty && mode == TrackingMode::Presenter ? input[0].id : -1),
                                "state identity");
                        require(state.has_subject() == (!empty && !invalid_box), "has subject follows box validity");
                        require(state.pose_usable == (!empty && !invalid_box && mode == TrackingMode::Presenter &&
                                                      pose == PoseFramingMode::Auto && offered == 2),
                                "all pose eligibility branches");
                        if (ptr != nullptr) {
                            require(same(state.pose_anchor.anchor_x, anchor.anchor_x) &&
                                        same(state.pose_anchor.estimated_head_top, anchor.estimated_head_top) &&
                                        state.pose_anchor.method == anchor.method &&
                                        state.pose_anchor.timestamp_ns == anchor.timestamp_ns &&
                                        state.pose_anchor.valid == anchor.valid,
                                    "anchor value copy");
                        }
                        if (!empty) {
                            const Rect expected =
                                mode == TrackingMode::Group
                                    ? union_rects(std::vector<Rect>{input.front().box, input.back().box})
                                    : input.front().box;
                            require(same(state.subject_box, expected), "selected box or group union");
                        } else {
                            require(same(state.subject_box, Rect{}), "empty subject box");
                        }
                    }
                }
            }
        }
    }
    auto state = make_presenter_state(tracks, TrackingMode::Presenter, PoseFramingMode::Auto, &anchor);
    anchor.anchor_x = -100;
    require(same(state.pose_anchor.anchor_x, 123.0f), "anchor ownership is a copy");
    const std::vector<PersonTrack> odd{track(1, {-0.0f, -0.0f, 0, 0}), track(2, {-12, 50, -3, 0}),
                                       track(3, {40, 70, 20, 10})};
    require(same(make_presenter_state(odd, TrackingMode::Group, PoseFramingMode::Off, nullptr).subject_box,
                 union_rects(std::vector<Rect>{odd[0].box, odd[1].box, odd[2].box})),
            "union keeps invalid boxes");
}

void body_and_facing_tests() {
    const auto set = [](PersonPose& p, PoseKeypointId id, float x, float y, float confidence = .9f) {
        p.keypoints[static_cast<size_t>(id)] = {x, y, confidence, true};
    };
    for (unsigned mask = 0; mask < 32; ++mask) {
        PersonPose p;
        unsigned expected_count = 0;
        for (unsigned i = 0; i < 5; ++i) {
            if (mask & (1u << i)) {
                set(p, static_cast<PoseKeypointId>(i), 10, 20);
                ++expected_count;
            }
        }
        const auto b = derive_pose_body_observation(p);
        require(b.head.visible == ((mask & 1) != 0 || (mask & 6) == 6), "head visibility: nose or both eyes");
        require(b.head.valid_keypoint_count == expected_count, "head valid point count");
        require(same(b.head.x, expected_count ? 10.0f : 0.0f) && same(b.head.y, expected_count ? 20.0f : 0.0f),
                "head means");
    }
    for (unsigned mask = 0; mask < 4; ++mask) {
        PersonPose p;
        for (auto pair : {std::array<PoseKeypointId, 2>{PoseKeypointId::LeftShoulder, PoseKeypointId::RightShoulder},
                          std::array<PoseKeypointId, 2>{PoseKeypointId::LeftHip, PoseKeypointId::RightHip},
                          std::array<PoseKeypointId, 2>{PoseKeypointId::LeftKnee, PoseKeypointId::RightKnee},
                          std::array<PoseKeypointId, 2>{PoseKeypointId::LeftAnkle, PoseKeypointId::RightAnkle}}) {
            if (mask & 1)
                set(p, pair[0], 3, 4);
            if (mask & 2)
                set(p, pair[1], 9, 12);
        }
        const auto b = derive_pose_body_observation(p);
        require(b.shoulders.visible == (mask == 3) && b.hips.visible == (mask == 3), "paired-region visibility");
        require(b.knees.visible == (mask != 0) && b.ankles.visible == (mask != 0), "single-point-region visibility");
        require(same(b.shoulder_width, mask == 3 ? 10.0f : 0.0f) && same(b.hip_width, mask == 3 ? 10.0f : 0.0f),
                "pair widths");
    }
    PersonPose p;
    p.person_confidence = .8f;
    set(p, PoseKeypointId::Nose, 0, 0, .9f);
    set(p, PoseKeypointId::LeftEye, -2, -1, .6f);
    set(p, PoseKeypointId::RightEye, 2, -1, .9f);
    set(p, PoseKeypointId::LeftShoulder, -5, 10);
    set(p, PoseKeypointId::RightShoulder, 5, 10);
    set(p, PoseKeypointId::LeftHip, -3, 30);
    set(p, PoseKeypointId::RightHip, 3, 30);
    auto b = derive_pose_body_observation(p);
    require(b.derived && same(b.person_confidence, .8f), "derived body and person confidence");
    require(std::fabs(b.head.y + 2.0f / 3.0f) < 1e-6f && std::fabs(b.head.confidence - .8f) < 1e-6f,
            "region coordinate and confidence means");
    require(same(b.shoulders.x, 0.0f) && same(b.shoulders.y, 10.0f) && same(b.hips.y, 30.0f), "shoulder/hip means");
    require(same(b.shoulder_width, 10.0f) && same(b.hip_width, 6.0f) && same(b.torso_length, 20.0f), "body distances");
    for (float x : {-3.0f, -2.0f, 0.0f, 2.0f, 3.0f}) {
        set(p, PoseKeypointId::Nose, x, 0);
        b = derive_pose_body_observation(p);
        const PoseFacing facing = x < -2 ? PoseFacing::Left : x > 2 ? PoseFacing::Right : PoseFacing::Front;
        require(b.facing == facing && same(b.facing_offset, x / 10.0f),
                "image-left/right facing sign and front boundary");
    }
    p.keypoints[0].valid = false;
    require(derive_pose_body_observation(p).facing == PoseFacing::Unknown, "missing nose facing unknown");
    set(p, PoseKeypointId::Nose, 3, 0);
    p.keypoints[static_cast<size_t>(PoseKeypointId::RightShoulder)].valid = false;
    require(derive_pose_body_observation(p).facing == PoseFacing::Unknown, "missing shoulder facing unknown");
    set(p, PoseKeypointId::LeftShoulder, 0, 10);
    set(p, PoseKeypointId::RightShoulder, .5f, 10);
    require(derive_pose_body_observation(p).facing == PoseFacing::Unknown &&
                same(derive_pose_body_observation(p).facing_offset, 0.0f),
            "subpixel shoulder span unknown");
    p.keypoints[static_cast<size_t>(PoseKeypointId::LeftEye)].valid = false;
    p.keypoints[static_cast<size_t>(PoseKeypointId::RightEye)].valid = false;
    set(p, PoseKeypointId::Nose, 3, 0, .29f);
    require(!derive_pose_body_observation(p).head.visible,
            "default confidence threshold rejects nose and incomplete face");
    PersonPose threshold;
    set(threshold, PoseKeypointId::Nose, 3, 4, .30f);
    require(derive_pose_body_observation(threshold).head.visible &&
                !derive_pose_body_observation(threshold, .31f).head.visible,
            "inclusive threshold and caller threshold");
    threshold.keypoints[0].x = std::numeric_limits<float>::infinity();
    require(!derive_pose_body_observation(threshold).head.visible, "non-finite point excluded");
    p.source_space_person_box = {0, 0, 100, 200};
    set(p, PoseKeypointId::LeftShoulder, 0, 10);
    set(p, PoseKeypointId::RightShoulder, .5f, 10);
    require(!derive_pose_framing_anchor(p, {0, 0, 100, 200}).body.derived, "early anchor return leaves empty body");
}

PresenterState body_state() {
    PresenterState state;
    state.kind = PresenterSubjectKind::SingleTrack;
    state.track_id = 7;
    state.subject_box = {0, 0, 300, 600};
    state.pose_usable = true;
    state.pose_anchor.valid = true;
    state.pose_anchor.timestamp_ns = 1;
    auto& body = state.pose_anchor.body;
    body.derived = true;
    body.shoulders.visible = body.hips.visible = body.knees.visible = true;
    body.shoulders.valid_keypoint_count = body.hips.valid_keypoint_count = 2;
    body.knees.valid_keypoint_count = 1;
    body.knees.confidence = .5f;
    body.hips.y = 0;
    body.knees.y = 117;
    body.torso_length = 200;
    body.shoulder_width = 100;
    body.facing = PoseFacing::Front;
    return state;
}

void posture_and_scale_tests() {
    static_assert(std::is_trivially_copyable_v<PresenterState>);
    static_assert(std::is_trivially_copyable_v<PresenterBodyEstimate>);
    PersonPose pose;
    auto set = [&](PoseKeypointId id, float x, float y) {
        pose.keypoints[static_cast<size_t>(id)] = {x, y, .9f, true};
    };
    set(PoseKeypointId::LeftShoulder, 0, 20);
    set(PoseKeypointId::RightShoulder, 20, 20);
    auto away = derive_pose_body_observation(pose);
    require(away.facing == PoseFacing::Away && away.facing_offset == 0, "no head and both shoulders gives Away");
    set(PoseKeypointId::Nose, 10, 0);
    require(derive_pose_body_observation(pose).facing != PoseFacing::Away, "visible head is not Away");
    pose.keypoints[static_cast<size_t>(PoseKeypointId::Nose)].valid = false;
    pose.keypoints[static_cast<size_t>(PoseKeypointId::RightShoulder)].valid = false;
    require(derive_pose_body_observation(pose).facing == PoseFacing::Unknown, "one shoulder is Unknown");

    auto state = body_state();
    auto& body = state.pose_anchor.body;
    auto c = classify_presenter_posture(body);
    require(c.classified && c.posture == PresenterPosture::Standing && c.knee_drop == .585,
            "standing threshold inclusive");
    body.knees.y = 66;
    c = classify_presenter_posture(body);
    require(c.classified && c.posture == PresenterPosture::Seated && c.knee_drop == .33, "seated threshold inclusive");
    body.knees.y = 40;
    require(classify_presenter_posture(body).posture == PresenterPosture::Crouched, "crouched class");
    require(classify_presenter_posture(body).classified, "knee confidence 0.5 accepted");
    body.knees.confidence = .49f;
    require(!classify_presenter_posture(body).classified, "knee confidence 0.49 rejected");
    body.knees.confidence = .5f;
    body.torso_length = 20;
    require(classify_presenter_posture(body).classified, "20px torso accepted");
    body.torso_length = 19.9f;
    require(!classify_presenter_posture(body).classified, "19.9px torso rejected");
    body.torso_length = 200;
    for (auto* region : {&body.shoulders, &body.hips, &body.knees}) {
        region->visible = false;
        require(!classify_presenter_posture(body).classified, "missing required region is unclassified");
        region->visible = true;
    }
    body.knees.y = std::numeric_limits<float>::infinity();
    require(!classify_presenter_posture(body).classified, "nonfinite knee drop ignored");

    PresenterBodyEstimator estimator;
    state = body_state();
    auto result = estimator.update(state, 0);
    require(result.posture == PresenterPosture::Standing && result.posture_measured, "new pose classified");
    require(result.scale_valid && result.scale_source == PresenterScaleSource::Shoulders &&
                std::fabs(result.scale_px - 157) < 1e-12,
            "front shoulder scale x1.57");
    require(std::fabs(result.apparent_extent - 600.0 / 157.0) < 1e-12, "apparent extent");
    state.pose_anchor.body.knees.y = 0;
    result = estimator.update(state, .1);
    require(result.posture == PresenterPosture::Standing && !result.posture_measured && result.knee_drop == 0,
            "unchanged timestamp does not reclassify");
    state.pose_anchor.timestamp_ns++;
    state.pose_anchor.body.knees.visible = false;
    result = estimator.update(state, .1);
    require(result.posture == PresenterPosture::Standing && !result.posture_measured,
            "unclassified new pose keeps posture");
    state.pose_usable = false;
    result = estimator.update(state, .25);
    require(result.posture == PresenterPosture::Unknown && result.scale_valid &&
                std::fabs(result.scale_age_ms - 250) < 1e-12,
            "invalid body makes posture Unknown and retains scale");
    state.pose_usable = true;
    state.pose_anchor.valid = false;
    require(estimator.update(state, 0).posture == PresenterPosture::Unknown, "invalid anchor is invalid body");
    state.pose_anchor.valid = true;
    state.pose_anchor.body.derived = false;
    require(estimator.update(state, 0).posture == PresenterPosture::Unknown, "underived body is invalid");
    state = body_state();
    state.track_id = 8;
    state.pose_anchor.body.shoulders.visible = false;
    result = estimator.update(state, 0);
    require(result.posture == PresenterPosture::Unknown && !result.scale_valid, "track change resets all state");
    state = body_state();
    estimator.update(state, 0);
    state.kind = PresenterSubjectKind::Group;
    result = estimator.update(state, .5);
    require(result.posture == PresenterPosture::Unknown && !result.scale_valid, "Group resets estimate");
    state = body_state();
    estimator.update(state, 0);
    state.kind = PresenterSubjectKind::None;
    require(!estimator.update(state, .5).scale_valid, "no subject resets estimate");
    estimator.reset();
    state = body_state();
    state.pose_anchor.body.facing = PoseFacing::Left;
    result = estimator.update(state, 0);
    require(result.scale_valid && result.scale_source == PresenterScaleSource::Torso && result.scale_px == 200,
            "Standing side-on torso sample");
    for (auto facing : {PoseFacing::Left, PoseFacing::Right, PoseFacing::Away, PoseFacing::Unknown}) {
        estimator.reset();
        state = body_state();
        state.pose_anchor.body.facing = facing;
        state.pose_anchor.body.knees.y = 40;
        require(!estimator.update(state, 0).scale_valid, "non-Standing side-on pose has no scale sample");
    }
    estimator.reset();
    state = body_state();
    state.pose_anchor.body.knees.visible = false;
    require(estimator.update(state, 0).scale_source == PresenterScaleSource::Shoulders,
            "front shoulders sample without classified posture");
    state.pose_anchor.timestamp_ns++;
    state.pose_anchor.body.shoulder_width = 200;
    result = estimator.update(state, .5);
    const double expected = 157 + (314 - 157) * (1 - std::exp(-1.0));
    require(std::fabs(result.scale_px - expected) < 1e-12 && result.scale_age_ms == 0,
            "half-second blend and sample age reset");
    result = estimator.update(state, .125);
    require(std::fabs(result.scale_age_ms - 125) < 1e-12 && !result.posture_measured, "age accumulates");
    require(estimator.update(state, -1).scale_age_ms == 125, "negative dt counts as zero");
    require(estimator.update(state, std::numeric_limits<double>::infinity()).scale_age_ms == 125,
            "nonfinite dt counts as zero");
    estimator.reset();
    state = body_state();
    state.pose_anchor.body.shoulder_width = std::numeric_limits<float>::infinity();
    require(!estimator.update(state, 0).scale_valid, "nonfinite shoulder sample ignored");
    estimator.reset();
    state = body_state();
    state.pose_anchor.body.shoulder_width = .9f;
    state.pose_anchor.body.knees.visible = false;
    require(!estimator.update(state, 0).scale_valid, "subpixel shoulder width and no posture: no sample");
    std::cout << "Posture and body scale tests passed\n";
}

void edge_and_motion_tests() {
    auto edges = presenter_edges({2, 2, 96, 96}, {100, 100});
    require(edges.touches_left && edges.touches_top && edges.touches_right && edges.touches_bottom,
            "inclusive 2px edge tolerance");
    edges = presenter_edges({2.01f, 2.01f, 95.98f, 95.98f}, {100, 100});
    require(!edges.touches_left && !edges.touches_top && !edges.touches_right && !edges.touches_bottom,
            "outside edge tolerance");
    for (auto box : {Rect{}, Rect{0, 0, -1, 100}, Rect{std::numeric_limits<float>::infinity(), 0, 1, 1}}) {
        edges = presenter_edges(box, {100, 100});
        require(!edges.touches_left && !edges.touches_top && !edges.touches_right && !edges.touches_bottom,
                "invalid box edges empty");
    }
    edges = presenter_edges({0, 0, 100, 100}, {});
    require(!edges.touches_left && !edges.touches_top && !edges.touches_right && !edges.touches_bottom,
            "invalid source edges empty");
    PresenterState state;
    state.kind = PresenterSubjectKind::SingleTrack;
    state.track_id = 1;
    state.subject_box = {100, 100, 100, 200};
    PresenterMotionEstimator estimator;
    require(!estimator.update(state, .05).valid, "first motion sample invalid");
    PresenterMotion motion;
    for (int i = 0; i < 300; ++i) {
        state.subject_box.x += .475f;
        state.subject_box.y -= .3f;
        state.subject_box.width += .05f;
        state.subject_box.height += .1f;
        motion = estimator.update(state, .05);
    }
    require(motion.valid && std::fabs(motion.velocity_x - 10) < .05f && std::fabs(motion.velocity_y + 5) < .05f &&
                std::fabs(motion.velocity_width - 1) < .05f && std::fabs(motion.velocity_height - 2) < .05f,
            "constant center/size velocity converges");
    for (double dt : {0.0, -1.0, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        const auto held = estimator.update(state, dt);
        require(held.valid == motion.valid && same(held.velocity_x, motion.velocity_x) &&
                    same(held.velocity_y, motion.velocity_y) && same(held.velocity_width, motion.velocity_width) &&
                    same(held.velocity_height, motion.velocity_height),
                "invalid dt leaves estimate unchanged");
    }
    state.track_id = 2;
    require(!estimator.update(state, .05).valid, "track change resets motion");
    require(estimator.update(state, .05).valid, "new identity gets its own second sample");
    state.kind = PresenterSubjectKind::Group;
    require(!estimator.update(state, .05).valid, "Group resets motion");
    state.kind = PresenterSubjectKind::None;
    require(!estimator.update(state, .05).valid, "no subject resets motion");
    state.kind = PresenterSubjectKind::SingleTrack;
    require(!estimator.update(state, .05).valid, "sample after no subject is invalid");
    state.subject_box.x = std::numeric_limits<float>::quiet_NaN();
    require(!estimator.update(state, .05).valid, "non-finite box resets motion");
    state.subject_box = {0, 0, 100, 100};
    estimator.update(state, .05);
    state.subject_box.x = 100;
    require(!estimator.update(state, std::numeric_limits<double>::min()).valid, "non-finite velocity resets motion");
    estimator.reset();
    require(!estimator.update(state, .05).valid, "explicit reset clears history");
}

bool same_legacy_anchor(const PoseFramingAnchor& a, const PoseFramingAnchor& b) {
    return same(a.anchor_x, b.anchor_x) && same(a.anchor_y, b.anchor_y) && same(a.head_center_x, b.head_center_x) &&
           same(a.head_center_y, b.head_center_y) && same(a.shoulder_center_x, b.shoulder_center_x) &&
           same(a.shoulder_center_y, b.shoulder_center_y) && same(a.shoulder_width, b.shoulder_width) &&
           same(a.estimated_head_top, b.estimated_head_top) &&
           same(a.estimated_upper_body_bounds, b.estimated_upper_body_bounds) && same(a.confidence, b.confidence) &&
           a.method == b.method && a.timestamp_ns == b.timestamp_ns && a.valid == b.valid;
}

void anchor_differential_test() {
    std::mt19937 rng(0x16020002u);
    const auto pick = [&rng](uint32_t n) { return rng() % n; };
    const auto value = [&pick]() {
        switch (pick(20)) {
        case 0:
            return std::numeric_limits<float>::quiet_NaN();
        case 1:
            return std::numeric_limits<float>::infinity();
        case 2:
            return -std::numeric_limits<float>::infinity();
        case 3:
            return -0.0f;
        default:
            return -300.0f + 2500.0f * static_cast<float>(pick(65536)) / 65535.0f;
        }
    };
    constexpr size_t poses = 60000;
    for (size_t i = 0; i < poses; ++i) {
        PersonPose pose;
        pose.person_confidence = pick(10) ? static_cast<float>(pick(65536)) / 65535.0f : value();
        pose.timestamp_ns = i * 1000000;
        pose.source_space_person_box = {value(), value(), value(), value()};
        for (auto& kp : pose.keypoints) {
            kp.x = value();
            kp.y = value();
            kp.confidence = pick(10) ? static_cast<float>(pick(65536)) / 65535.0f : value();
            kp.valid = pick(3) != 0;
        }
        const Rect box{value(), value(), value(), value()};
        const float threshold = pick(3) ? .30f : .7f;
        const auto expected = reference::derive_pose_framing_anchor(pose, box, threshold);
        const auto actual = derive_pose_framing_anchor(pose, box, threshold);
        if (!same_legacy_anchor(actual, expected)) {
            std::cerr << "Anchor differential mismatch at pose " << i << '\n';
            throw std::runtime_error("legacy anchor field changed");
        }
    }
    std::cout << "Anchor differential poses: " << poses << ", differences: 0\n";
}

void differential_test() {
    std::mt19937 rng(0x16010001u);
    // Explicit integer scaling; no implementation-dependent standard distributions.
    const auto pick = [&rng](uint32_t n) { return rng() % n; };
    const auto scaled = [&pick](float lo, float hi) {
        return lo + (hi - lo) * (static_cast<float>(pick(65536)) / 65535.0f);
    };
    constexpr size_t ticks = 120000;
    std::array<size_t, 6> counts{};
    CropController actual;
    reference::CropController expected;
    std::vector<PersonTrack> tracks;
    tracks.reserve(4);
    const auto started = std::chrono::steady_clock::now();
    for (size_t tick = 0; tick < ticks; ++tick) {
        if (tick % 997 == 0 || pick(193) == 0) {
            actual.reset();
            expected.reset();
            require(same(actual.current_crop(), expected.current_crop()) &&
                        same(actual.target_crop(), expected.target_crop()) && actual.has_crop() == expected.has_crop(),
                    "reset crop state");
        }
        Size source{scaled(100, 3840), scaled(100, 2160)};
        switch (pick(12)) {
        case 0:
            source.width = 0;
            break;
        case 1:
            source.height = -1;
            break;
        case 2:
            source = {};
            break;
        default:
            break;
        }
        tracks.clear();
        const size_t n = pick(5);
        for (size_t i = 0; i < n; ++i) {
            Rect box{scaled(-300, 3500), scaled(-200, 1800), scaled(1, 800), scaled(1, 1200)};
            switch (pick(8)) {
            case 0:
                box.width = 0;
                break;
            case 1:
                box.height = -10;
                break;
            case 2:
                box = {-0.0f, 0.0f, 0.0f, -0.0f};
                break;
            default:
                break;
            }
            tracks.push_back(track(static_cast<int>(i + 1), box, scaled(0, 1)));
        }
        if (tracks.size() > 1 && pick(3) == 0) {
            tracks[1].box = tracks[0].box;
            tracks[1].box.x += 100;
            tracks[1].confidence = tracks[0].confidence;
        }
        AutoFramingSettings settings = default_settings();
        settings.tracking_mode = pick(2) ? TrackingMode::Presenter : TrackingMode::Group;
        constexpr std::array<FramingPreset, 4> presets{FramingPreset::Balanced, FramingPreset::Tight,
                                                       FramingPreset::Headroom, FramingPreset::FullBody};
        settings.framing_preset = presets[pick(4)];
        settings.pose_framing_mode = pick(2) ? PoseFramingMode::Auto : PoseFramingMode::Off;
        if (settings.framing_preset == FramingPreset::Headroom || settings.framing_preset == FramingPreset::Tight) {
            settings.pose_framing_mode = PoseFramingMode::Off;
        }
        settings.min_zoom = scaled(-1, 10);
        settings.max_zoom = scaled(-1, 10);
        settings.dead_zone = scaled(-0.1f, 0.6f);
        settings.tracking_speed = scaled(-0.1f, 1.2f);
        PoseFramingAnchor anchor;
        anchor.valid = pick(3) != 0;
        anchor.anchor_x = scaled(-100, 3900);
        anchor.anchor_y = scaled(-100, 2200);
        anchor.estimated_head_top = scaled(-100, 1600);
        anchor.shoulder_width = scaled(0, 700);
        anchor.method = static_cast<PoseAnchorMethod>(pick(5));
        const PoseFramingAnchor* offered = pick(3) == 0 ? nullptr : &anchor;
        auto state = make_presenter_state(tracks, settings.tracking_mode, settings.pose_framing_mode, offered);
        state.edges = {pick(2) != 0, pick(2) != 0, pick(2) != 0, pick(2) != 0};
        state.motion = {pick(2) != 0, scaled(-5000, 5000), scaled(-5000, 5000), scaled(-5000, 5000),
                        scaled(-5000, 5000)};
        state.body_estimate = {static_cast<PresenterPosture>(pick(4)),
                               pick(2) != 0,
                               scaled(-10, 10),
                               pick(2) != 0,
                               scaled(-10, 2000),
                               static_cast<PresenterScaleSource>(pick(3)),
                               scaled(-1, 10000),
                               scaled(-10, 100)};
        auto& body = state.pose_anchor.body;
        body.derived = pick(2) != 0;
        body.person_confidence = scaled(-1, 2);
        body.shoulder_width = scaled(-10, 1000);
        body.hip_width = scaled(-10, 1000);
        body.torso_length = scaled(-10, 2000);
        body.facing = static_cast<PoseFacing>(pick(5));
        body.facing_offset = scaled(-4, 4);
        for (auto* region : {&body.head, &body.shoulders, &body.hips, &body.knees, &body.ankles}) {
            region->x = scaled(-1000, 5000);
            region->y = scaled(-1000, 5000);
            region->confidence = scaled(-1, 2);
            region->valid_keypoint_count = pick(6);
            region->visible = pick(2) != 0;
        }
        if (pick(7) == 0) {
            body.head.x = std::numeric_limits<float>::quiet_NaN();
            body.facing_offset = std::numeric_limits<float>::infinity();
            state.motion.velocity_x = std::numeric_limits<float>::quiet_NaN();
        }
        // Steps 6 and 8 read SingleTrack motion. Withhold it here because the Phase 16 reference has no motion.
        if (state.kind == PresenterSubjectKind::SingleTrack && state.subject_box.valid() && state.motion.valid) {
            state.motion.valid = false;
            ++counts[5];
        }
        if (settings.tracking_mode == TrackingMode::Presenter && state.has_subject()) {
            ++counts[state.pose_usable ? 0 : 1];
        }
        if (settings.tracking_mode == TrackingMode::Group && offered != nullptr && offered->valid)
            ++counts[2];
        if (!state.has_subject())
            ++counts[3];
        if (!source.valid())
            ++counts[4];
        constexpr std::array<double, 8> dts{0.0, -0.0, -0.1, 1.0 / 60.0, 1.0 / 30.0, 0.25, 2.0, 120.0};
        const double dt = dts[pick(static_cast<uint32_t>(dts.size()))];
        const Rect want = expected.update(source, tracks, settings, dt, offered);
        const Rect got = actual.update(source, state, settings, dt);
        const auto& a = actual.motion_diagnostics();
        const auto& b = expected.motion_diagnostics();
        if (!(same(got, want) && same(actual.current_crop(), expected.current_crop()) &&
              same(actual.target_crop(), expected.target_crop()) && actual.has_crop() == expected.has_crop() &&
              same(a.raw_target_delta_px, b.raw_target_delta_px) && same(a.target_delta_px, b.target_delta_px) &&
              same(a.current_delta_px, b.current_delta_px) && a.target_jump_limited == b.target_jump_limited)) {
            std::cerr << "Differential mismatch at tick " << tick << '\n';
            throw std::runtime_error("bitwise controller difference");
        }
    }
    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    constexpr std::array<const char*, 6> names{
        "Presenter with pose used", "Presenter with pose not used",    "Group with valid anchor offered", "no subject",
        "invalid source",           "SingleTrack with motion withheld"};
    for (size_t i = 0; i < counts.size(); ++i) {
        std::cout << names[i] << ": " << counts[i] << '\n';
        require(counts[i] != 0, "missing differential branch coverage");
    }
    std::cout << "Differential ticks: " << ticks << ", differences: 0, seconds: " << elapsed << '\n';
    require(elapsed < 5.0, "differential sequence exceeded 5 seconds");
}

} // namespace

int main() {
    try {
        selection_tests();
        state_tests();
        body_and_facing_tests();
        posture_and_scale_tests();
        edge_and_motion_tests();
        anchor_differential_test();
        differential_test();
        std::cout << "Presenter state tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
