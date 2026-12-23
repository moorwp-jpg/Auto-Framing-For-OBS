// Include the frozen implementation first so its unqualified calls resolve within reference.
#include "crop_controller_reference.hpp"
#include "crop_controller.hpp"
#include <cstring>
#include <random>
#include "letterbox.hpp"
#include "yuv.hpp"

#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

using namespace autoframing;

namespace {

Rect update(CropController& controller, const Size& source_size, const std::vector<PersonTrack>& tracks,
            const AutoFramingSettings& settings, double dt, const PoseFramingAnchor* pose_anchor = nullptr) {
    return controller.update(
        source_size, make_presenter_state(tracks, settings.tracking_mode, settings.pose_framing_mode, pose_anchor),
        settings, dt);
}

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void require_near(float actual, float expected, float tolerance, const std::string& message) {
    if (std::fabs(actual - expected) > tolerance) {
        throw std::runtime_error(message + " actual=" + std::to_string(actual) +
                                 " expected=" + std::to_string(expected));
    }
}

PersonTrack track(int id, Rect box) {
    PersonTrack person;
    person.id = id;
    person.box = box;
    person.confidence = 0.9f;
    return person;
}

void crop_stays_in_bounds_and_respects_max_zoom() {
    CropController controller;
    AutoFramingSettings settings = default_settings();
    settings.max_zoom = 2.0;
    settings.tracking_speed = 1.0;
    settings.dead_zone = 0.0;

    const Rect crop =
        update(controller, {1920.0f, 1080.0f}, {track(1, {900.0f, 420.0f, 80.0f, 220.0f})}, settings, 1.0);

    require(crop.x >= 0.0f && crop.y >= 0.0f, "crop min bounds");
    require(crop.right() <= 1920.0f && crop.bottom() <= 1080.0f, "crop max bounds");
    require(crop.width >= 960.0f && crop.height >= 540.0f, "max zoom is enforced");
    require_near(crop.width / crop.height, 16.0f / 9.0f, 0.001f, "aspect ratio is preserved");
}

void nan_subject_positions_fall_back_to_full_frame() {
    constexpr Size source{13565.0f, 10945.0f};
    constexpr Rect subject{6000.0f, 2992.77f, 2608.02f, 401.818f};
    constexpr float nan = std::numeric_limits<float>::quiet_NaN();
    constexpr double dt = 1.0 / 60.0;
    const auto settings = default_settings();

    for (const bool nan_x : {true, false}) {
        CropController controller;
        PresenterState presenter;
        presenter.kind = PresenterSubjectKind::SingleTrack;
        presenter.track_id = 1;
        presenter.subject_box = subject;
        (nan_x ? presenter.subject_box.x : presenter.subject_box.y) = nan;
        const std::string position = nan_x ? "NaN x" : "NaN y";

        const Rect first = controller.update(source, presenter, settings, dt, FramingState::Tracking);
        require(first.finite() && first.x == 0.0f && first.y == 0.0f && first.width == source.width &&
                    first.height == source.height,
                position + " returns the full frame on the first tick");
        for (int tick = 0; tick < 10; ++tick) {
            require(controller.update(source, presenter, settings, dt, FramingState::Tracking).finite(),
                    position + " keeps the crop finite on subsequent ticks");
        }
    }

    CropController controller;
    reference::CropController baseline;
    const std::vector<PersonTrack> tracks{track(1, subject)};
    for (int tick = 0; tick < 11; ++tick) {
        const Rect actual = update(controller, source, tracks, settings, dt);
        const Rect expected = baseline.update(source, tracks, settings, dt);
        require(actual.finite() && actual.width < source.width && std::memcmp(&actual, &expected, sizeof(Rect)) == 0,
                "finite subject keeps the exact pre-guard crop");
    }
}

void crop_eases_back_to_full_frame_without_target() {
    CropController controller;
    AutoFramingSettings settings = default_settings();
    settings.max_zoom = 3.0;
    settings.tracking_speed = 1.0;
    settings.dead_zone = 0.0;

    update(controller, {1280.0f, 720.0f}, {track(1, {520.0f, 210.0f, 120.0f, 320.0f})}, settings, 1.0);
    Rect crop = {};
    for (int i = 0; i < 90; ++i) {
        crop = update(controller, {1280.0f, 720.0f}, {}, settings, 1.0 / 60.0);
    }

    require_near(crop.x, 0.0f, 2.5f, "no-target x returns to full frame");
    require_near(crop.y, 0.0f, 2.5f, "no-target y returns to full frame");
    require_near(crop.width, 1280.0f, 2.5f, "no-target width returns to full frame");
    require_near(crop.height, 720.0f, 2.5f, "no-target height returns to full frame");
}

void min_zoom_one_preserves_full_frame_for_large_tracked_subject() {
    CropController controller;
    AutoFramingSettings settings = default_settings();
    settings.min_zoom = 1.0;
    settings.max_zoom = 4.0;
    settings.framing_preset = FramingPreset::FullBody;
    settings.tracking_speed = 1.0;
    settings.dead_zone = 0.0;

    const Rect crop = update(controller, {1280.0f, 720.0f}, {track(1, {0.0f, 0.0f, 1280.0f, 720.0f})}, settings, 1.0);

    require_near(crop.x, 0.0f, 0.001f, "min zoom 1 x remains full frame");
    require_near(crop.y, 0.0f, 0.001f, "min zoom 1 y remains full frame");
    require_near(crop.width, 1280.0f, 0.001f, "min zoom 1 width remains full frame");
    require_near(crop.height, 720.0f, 0.001f, "min zoom 1 height remains full frame");
}

void min_zoom_keeps_tracked_subject_zoomed_in() {
    CropController controller;
    AutoFramingSettings settings = default_settings();
    settings.min_zoom = 1.5;
    settings.max_zoom = 4.0;
    settings.framing_preset = FramingPreset::FullBody;
    settings.tracking_speed = 1.0;
    settings.dead_zone = 0.0;

    const Rect crop = update(controller, {1280.0f, 720.0f}, {track(1, {0.0f, 0.0f, 1280.0f, 720.0f})}, settings, 1.0);

    require(crop.width <= 1280.0f / 1.5f + 0.001f, "min zoom limits tracked crop width");
    require(crop.height <= 720.0f / 1.5f + 0.001f, "min zoom limits tracked crop height");
    require_near(crop.width / crop.height, 16.0f / 9.0f, 0.001f, "min zoom preserves aspect ratio");
}

void no_target_return_reaches_full_frame_with_min_zoom() {
    CropController controller;
    AutoFramingSettings settings = default_settings();
    settings.min_zoom = 1.5;
    settings.max_zoom = 4.0;
    settings.framing_preset = FramingPreset::FullBody;
    settings.tracking_speed = 1.0;
    settings.dead_zone = 0.0;

    update(controller, {1280.0f, 720.0f}, {track(1, {0.0f, 0.0f, 1280.0f, 720.0f})}, settings, 1.0);
    Rect crop = {};
    for (int i = 0; i < 120; ++i) {
        crop = update(controller, {1280.0f, 720.0f}, {}, settings, 1.0 / 60.0);
    }

    require_near(crop.x, 0.0f, 2.5f, "min zoom no-target x returns to full frame");
    require_near(crop.y, 0.0f, 2.5f, "min zoom no-target y returns to full frame");
    require_near(crop.width, 1280.0f, 2.5f, "min zoom no-target width returns to full frame");
    require_near(crop.height, 720.0f, 2.5f, "min zoom no-target height returns to full frame");
}

void min_zoom_clamps_to_max_zoom() {
    CropController controller;
    AutoFramingSettings settings = default_settings();
    settings.min_zoom = 3.0;
    settings.max_zoom = 2.0;
    settings.tracking_speed = 1.0;
    settings.dead_zone = 0.0;

    const Rect crop = update(controller, {1280.0f, 720.0f}, {track(1, {600.0f, 300.0f, 80.0f, 180.0f})}, settings, 1.0);

    require_near(crop.width, 640.0f, 0.001f, "min zoom clamps to max zoom width");
    require_near(crop.height, 360.0f, 0.001f, "min zoom clamps to max zoom height");
}

void group_mode_contains_people() {
    CropController controller;
    AutoFramingSettings settings = default_settings();
    settings.tracking_mode = TrackingMode::Group;
    settings.max_zoom = 4.0;

    const Rect crop = update(controller, {1920.0f, 1080.0f},
                             {track(1, {220.0f, 350.0f, 170.0f, 430.0f}), track(2, {1450.0f, 330.0f, 180.0f, 450.0f})},
                             settings, 1.0);

    require(crop.left() <= 220.0f, "group crop contains left subject");
    require(crop.right() >= 1630.0f, "group crop contains right subject");
}

void target_crop_smoothing_helper_limits_one_frame_jump() {
    const Rect previous{0.0f, 0.0f, 960.0f, 540.0f};
    const Rect raw{640.0f, 0.0f, 960.0f, 540.0f};
    const Rect smoothed = smooth_target_crop(previous, raw, 1.0, 1.0 / 60.0);

    require(smoothed.center_x() > previous.center_x(), "target helper moves toward raw target");
    require(smoothed.center_x() < raw.center_x(), "target helper does not snap to raw target");
    require(crop_delta_pixels(previous, smoothed) < crop_delta_pixels(previous, raw) * 0.35f,
            "target helper limits one-frame delta");
}

void large_target_jump_is_limited_before_rendered_crop_moves() {
    CropController controller;
    AutoFramingSettings settings = default_settings();
    settings.max_zoom = 3.0;
    settings.tracking_speed = 1.0;
    settings.dead_zone = 0.0;

    const Size source{1920.0f, 1080.0f};
    update(controller, source, {track(1, {120.0f, 310.0f, 180.0f, 460.0f})}, settings, 1.0);
    update(controller, source, {track(1, {1380.0f, 310.0f, 180.0f, 460.0f})}, settings, 1.0 / 60.0);
    const CropMotionDiagnostics diagnostics = controller.motion_diagnostics();

    require(diagnostics.raw_target_delta_px > 120.0f, "raw target jump is large enough for the test");
    require(diagnostics.target_jump_limited, "large target jump is marked as limited");
    require(diagnostics.target_delta_px < diagnostics.raw_target_delta_px * 0.35f,
            "target crop smoothing limits the jump");
    require(diagnostics.current_delta_px < diagnostics.target_delta_px,
            "rendered crop follows the limited target instead of the raw jump");
}

void dead_zone_holds_center_for_small_motion() {
    CropController controller;
    AutoFramingSettings settings = default_settings();
    settings.max_zoom = 3.0;
    settings.tracking_speed = 1.0;
    settings.dead_zone = 0.4;

    Rect first = update(controller, {1920.0f, 1080.0f}, {track(1, {830.0f, 320.0f, 240.0f, 500.0f})}, settings, 1.0);
    Rect second = update(controller, {1920.0f, 1080.0f}, {track(1, {850.0f, 320.0f, 240.0f, 500.0f})}, settings, 1.0);

    require_near(second.center_x(), first.center_x(), 0.5f, "dead zone keeps crop center stable");
}

void soft_dead_zone_softens_motion_between_inner_and_outer_zone() {
    CropController controller;
    AutoFramingSettings settings = default_settings();
    settings.max_zoom = 6.0;
    settings.tracking_speed = 1.0;
    settings.dead_zone = 0.4;

    const Size source{3840.0f, 2160.0f};
    const Rect first = update(controller, source, {track(1, {940.0f, 760.0f, 120.0f, 320.0f})}, settings, 1.0);
    update(controller, source, {track(1, {1080.0f, 760.0f, 120.0f, 320.0f})}, settings, 1.0);
    const Rect softened_target = controller.target_crop();

    require(softened_target.center_x() > first.center_x(), "soft dead zone moves toward mid-zone target");
    require(softened_target.center_x() < first.center_x() + 140.0f,
            "soft dead zone does not jump fully to mid-zone target");
}

void soft_dead_zone_freezes_inside_inner_zone() {
    CropController controller;
    AutoFramingSettings settings = default_settings();
    settings.max_zoom = 6.0;
    settings.tracking_speed = 1.0;
    settings.dead_zone = 0.4;

    const Size source{3840.0f, 2160.0f};
    const Rect first = update(controller, source, {track(1, {940.0f, 760.0f, 120.0f, 320.0f})}, settings, 1.0);
    update(controller, source, {track(1, {990.0f, 760.0f, 120.0f, 320.0f})}, settings, 1.0);
    const Rect inner_target = controller.target_crop();

    require_near(inner_target.center_x(), first.center_x(), 0.5f, "inner dead zone freezes horizontal target");
    require_near(inner_target.center_y(), first.center_y(), 0.5f, "inner dead zone freezes vertical target");
}

void soft_dead_zone_keeps_outer_target_unchanged() {
    CropController softened_controller;
    CropController full_tracking_controller;
    AutoFramingSettings softened_settings = default_settings();
    softened_settings.max_zoom = 6.0;
    softened_settings.tracking_speed = 1.0;
    softened_settings.dead_zone = 0.4;
    AutoFramingSettings full_tracking_settings = softened_settings;
    full_tracking_settings.dead_zone = 0.0;

    const Size source{3840.0f, 2160.0f};
    update(softened_controller, source, {track(1, {940.0f, 760.0f, 120.0f, 320.0f})}, softened_settings, 1.0);
    update(full_tracking_controller, source, {track(1, {940.0f, 760.0f, 120.0f, 320.0f})}, full_tracking_settings, 1.0);

    update(softened_controller, source, {track(1, {1220.0f, 760.0f, 120.0f, 320.0f})}, softened_settings, 1.0);
    update(full_tracking_controller, source, {track(1, {1220.0f, 760.0f, 120.0f, 320.0f})}, full_tracking_settings,
           1.0);

    const Rect softened_target = softened_controller.target_crop();
    const Rect full_target = full_tracking_controller.target_crop();
    require_near(softened_target.center_x(), full_target.center_x(), 0.5f,
                 "outer dead zone uses full horizontal tracking");
    require_near(softened_target.center_y(), full_target.center_y(), 0.5f,
                 "outer dead zone uses full vertical tracking");
}

void soft_dead_zone_applies_per_axis() {
    CropController softened_controller;
    CropController full_tracking_controller;
    AutoFramingSettings softened_settings = default_settings();
    softened_settings.max_zoom = 6.0;
    softened_settings.tracking_speed = 1.0;
    softened_settings.dead_zone = 0.4;
    AutoFramingSettings full_tracking_settings = softened_settings;
    full_tracking_settings.dead_zone = 0.0;

    const Size source{3840.0f, 2160.0f};
    const Rect first =
        update(softened_controller, source, {track(1, {940.0f, 760.0f, 120.0f, 320.0f})}, softened_settings, 1.0);
    update(full_tracking_controller, source, {track(1, {940.0f, 760.0f, 120.0f, 320.0f})}, full_tracking_settings, 1.0);

    update(softened_controller, source, {track(1, {1220.0f, 800.0f, 120.0f, 320.0f})}, softened_settings, 1.0);
    update(full_tracking_controller, source, {track(1, {1220.0f, 800.0f, 120.0f, 320.0f})}, full_tracking_settings,
           1.0);

    const Rect softened_target = softened_controller.target_crop();
    const Rect full_target = full_tracking_controller.target_crop();
    require_near(softened_target.center_x(), full_target.center_x(), 0.5f,
                 "soft dead zone allows full tracking outside horizontal outer zone");
    require_near(softened_target.center_y(), first.center_y(), 0.5f,
                 "soft dead zone freezes vertical target inside inner zone");
}

void tight_framing_uses_head_and_shoulders_region() {
    CropController tight_controller;
    CropController balanced_controller;
    AutoFramingSettings tight_settings = default_settings();
    tight_settings.framing_preset = FramingPreset::Tight;
    tight_settings.max_zoom = 6.0;
    tight_settings.dead_zone = 0.0;
    AutoFramingSettings balanced_settings = tight_settings;
    balanced_settings.framing_preset = FramingPreset::Balanced;

    const Size source{1920.0f, 1080.0f};
    const PersonTrack subject = track(1, {820.0f, 220.0f, 220.0f, 720.0f});
    const Rect tight = update(tight_controller, source, {subject}, tight_settings, 1.0);
    const Rect balanced = update(balanced_controller, source, {subject}, balanced_settings, 1.0);

    require(tight.width < balanced.width, "tight framing is narrower than balanced for a full-body subject");
    require(tight.height < balanced.height, "tight framing is shorter than balanced for a full-body subject");
    require(tight.center_y() < subject.box.center_y(), "tight framing centers above the full-body center");
}

void letterboxed_model_box_maps_to_source_coordinates() {
    LetterboxInfo letterbox;
    letterbox.input_width = 416;
    letterbox.input_height = 416;
    letterbox.resized_width = 416;
    letterbox.resized_height = 312;
    letterbox.scale = 0.65f;
    letterbox.pad_x = 0.0f;
    letterbox.pad_y = 0.0f;

    const Rect source_box =
        map_letterboxed_model_box_to_source({65.0f, 32.5f, 130.0f, 65.0f}, letterbox, {640.0f, 480.0f});

    require_near(source_box.x, 100.0f, 0.001f, "letterbox x maps to source");
    require_near(source_box.y, 50.0f, 0.001f, "letterbox y maps to source");
    require_near(source_box.width, 200.0f, 0.001f, "letterbox width maps to source");
    require_near(source_box.height, 100.0f, 0.001f, "letterbox height maps to source");
}

void packed_yuv_odd_trailing_pixel_does_not_require_second_pixel_bytes() {
    const uint8_t yuy2_tail[] = {90, 120};
    const PackedYuvGroup yuy2 = decode_packed_yuv_group(yuy2_tail, PackedYuvFormat::Yuy2, false);
    require(yuy2.y0 == 90, "YUY2 trailing pixel Y is decoded");
    require(yuy2.u == 120, "YUY2 trailing pixel U is decoded");
    require(yuy2.v == 128, "YUY2 trailing pixel missing V is neutral");
    require(!yuy2.has_second_pixel, "YUY2 trailing pixel has no second pixel");

    const uint8_t uyvy_tail[] = {121, 91};
    const PackedYuvGroup uyvy = decode_packed_yuv_group(uyvy_tail, PackedYuvFormat::Uyvy, false);
    require(uyvy.y0 == 91, "UYVY trailing pixel Y is decoded");
    require(uyvy.u == 121, "UYVY trailing pixel U is decoded");
    require(uyvy.v == 128, "UYVY trailing pixel missing V is neutral");
    require(!uyvy.has_second_pixel, "UYVY trailing pixel has no second pixel");

    const uint8_t yvyu_tail[] = {92, 122};
    const PackedYuvGroup yvyu = decode_packed_yuv_group(yvyu_tail, PackedYuvFormat::Yvyu, false);
    require(yvyu.y0 == 92, "YVYU trailing pixel Y is decoded");
    require(yvyu.u == 128, "YVYU trailing pixel missing U is neutral");
    require(yvyu.v == 122, "YVYU trailing pixel V is decoded");
    require(!yvyu.has_second_pixel, "YVYU trailing pixel has no second pixel");
}

void packed_yuv_even_pixel_pair_still_decodes_both_pixels() {
    const uint8_t yuy2_pair[] = {90, 120, 91, 122};
    const PackedYuvGroup yuy2 = decode_packed_yuv_group(yuy2_pair, PackedYuvFormat::Yuy2, true);
    require(yuy2.y0 == 90 && yuy2.y1 == 91, "YUY2 pair Ys are decoded");
    require(yuy2.u == 120 && yuy2.v == 122, "YUY2 pair chroma is decoded");
    require(yuy2.has_second_pixel, "YUY2 pair has second pixel");

    const uint8_t uyvy_pair[] = {120, 90, 122, 91};
    const PackedYuvGroup uyvy = decode_packed_yuv_group(uyvy_pair, PackedYuvFormat::Uyvy, true);
    require(uyvy.y0 == 90 && uyvy.y1 == 91, "UYVY pair Ys are decoded");
    require(uyvy.u == 120 && uyvy.v == 122, "UYVY pair chroma is decoded");
    require(uyvy.has_second_pixel, "UYVY pair has second pixel");

    const uint8_t yvyu_pair[] = {90, 122, 91, 120};
    const PackedYuvGroup yvyu = decode_packed_yuv_group(yvyu_pair, PackedYuvFormat::Yvyu, true);
    require(yvyu.y0 == 90 && yvyu.y1 == 91, "YVYU pair Ys are decoded");
    require(yvyu.u == 120 && yvyu.v == 122, "YVYU pair chroma is decoded");
    require(yvyu.has_second_pixel, "YVYU pair has second pixel");
}

bool replay_rect_equal(const Rect& a, const Rect& b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

void restore_continues_and_target_diagnostics_cover_all_paths() {
    const Size source{1920, 1080};
    auto settings = default_settings();
    settings.max_zoom = 4;
    settings.dead_zone = .4;
    PresenterState p;
    p.kind = PresenterSubjectKind::SingleTrack;
    p.subject_box = {810, 260, 120, 250};
    p.pose_usable = true;
    p.pose_anchor.valid = true;
    p.pose_anchor.anchor_x = 870.123474f;
    p.pose_anchor.shoulder_width = 85.123456f;
    p.pose_anchor.estimated_head_top = 250.456787f;

    for (const auto branch : {CropTargetBranch::Pose, CropTargetBranch::Box, CropTargetBranch::None}) {
        settings.framing_preset = FramingPreset::Tight;
        p.pose_usable = branch == CropTargetBranch::Pose;
        p.subject_box = branch == CropTargetBranch::None ? Rect{} : Rect{810, 260, 120, 250};
        CropController continuing;
        const auto first = continuing.update(source, p, settings, .016);
        require(continuing.target_diagnostics().branch == branch, "first crop branch");
        require(replay_rect_equal(continuing.target_diagnostics().raw_target, first), "first raw target");
        require(continuing.target_diagnostics().intent.valid(), "first intent is recorded");
        if (branch == CropTargetBranch::None)
            require(replay_rect_equal(first, {0, 0, 1920, 1080}), "no-subject intent is full frame");
        continuing.update(source, p, settings, .017);
        CropController restored;
        restored.restore(continuing.current_crop(), continuing.target_crop(), continuing.steady_state());
        require(restored.has_crop(), "restore sets has_crop");
        require(restored.motion_diagnostics().current_delta_px == 0 &&
                    restored.target_diagnostics().branch == CropTargetBranch::None &&
                    !restored.target_diagnostics().intent.valid(),
                "restore clears diagnostics");
        p.subject_box.x += 12;
        continuing.update(source, p, settings, .013456789);
        restored.update(source, p, settings, .013456789);
        require(replay_rect_equal(restored.current_crop(), continuing.current_crop()) &&
                    replay_rect_equal(restored.target_crop(), continuing.target_crop()),
                "restore then update equals uninterrupted controller");
        require(restored.target_diagnostics().branch == branch, "continued branch");
        restored.reset();
        require(!restored.has_crop() && !restored.target_diagnostics().raw_target.valid(), "reset clears diagnostics");
        restored.update(source, p, settings, .02);
        require(restored.target_diagnostics().branch == branch, "branch after reset");
        restored.update({}, p, settings, .02);
        require(!restored.has_crop() && restored.target_diagnostics().branch == CropTargetBranch::None &&
                    !restored.target_diagnostics().intent.valid() && !restored.target_diagnostics().raw_target.valid(),
                "invalid source clears target diagnostics");
    }
    p.subject_box = {810, 260, 120, 250};
    p.pose_usable = false;
    settings.framing_preset = FramingPreset::Balanced;
    CropController dead_zone;
    dead_zone.update(source, p, settings, .016);
    p.subject_box.x += 12;
    dead_zone.update(source, p, settings, .016);
    const auto& d = dead_zone.target_diagnostics();
    require(d.branch == CropTargetBranch::Box && d.intent.center_x() != d.raw_target.center_x(),
            "intent precedes dead zone center movement");
    require(d.intent.width == d.raw_target.width && d.intent.height == d.raw_target.height,
            "dead zone preserves target dimensions");
}

PresenterState steady_presenter() {
    PresenterState p;
    p.kind = PresenterSubjectKind::SingleTrack;
    p.track_id = 1;
    p.subject_box = {800, 260, 300, 700};
    p.pose_usable = true;
    p.pose_anchor.valid = true;
    p.pose_anchor.anchor_x = 960;
    p.pose_anchor.shoulder_width = 180;
    p.pose_anchor.estimated_head_top = 300;
    return p;
}
AutoFramingSettings steady_settings(FramingPreset preset = FramingPreset::Headroom) {
    auto s = default_settings();
    s.framing_preset = preset;
    s.min_zoom = 1;
    s.max_zoom = 2.4;
    s.dead_zone = .12;
    s.tracking_speed = .32;
    return s;
}

void still_horizontal_dead_zone_widths() {
    auto p = steady_presenter();
    p.motion.valid = true;
    const auto check = [&](double setting, double expected) {
        const double actual = horizontal_dead_zone_width(p, setting);
        require(std::isfinite(actual) && std::abs(actual - expected) <= 1e-9,
                "still horizontal width: " + std::to_string(actual) + " expected " + std::to_string(expected));
    };
    for (const auto& sample :
         std::vector<std::pair<float, double>>{{0, .30}, {45, .30}, {97.5f, .21}, {150, .12}, {600, .12}}) {
        for (float sign : {-1.0f, 1.0f}) {
            p.motion.velocity_x = sign * sample.first;
            check(.12, sample.second);
        }
    }
    for (float velocity : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                           -std::numeric_limits<float>::infinity()}) {
        p.motion.velocity_x = velocity;
        require(horizontal_dead_zone_width(p, .12) == .12, "non-finite motion keeps configured width exactly");
    }
    p.motion.velocity_x = 0;
    check(.20, .45);
    check(0, 0);
    p.kind = PresenterSubjectKind::Group;
    check(.12, .12);
    p.kind = PresenterSubjectKind::None;
    check(.12, .12);
    p.kind = PresenterSubjectKind::SingleTrack;
    p.subject_box = {};
    check(.12, .12);
    p = steady_presenter();
    p.motion.velocity_x = 0;
    check(.12, .12);
}

void require_same_crop(const Rect& actual, const Rect& expected, const std::string& message) {
    require(actual.x == expected.x && actual.y == expected.y && actual.width == expected.width &&
                actual.height == expected.height,
            message);
}

void require_shifted_intent(const Rect& actual, const Rect& base, double lead) {
    require(std::isfinite(actual.x), "lead intent x must be finite");
    require_near(actual.x, static_cast<float>(base.x + lead), .002f, "movement lead shifts intent x");
    require(actual.y == base.y && actual.width == base.width && actual.height == base.height,
            "movement lead preserves intent y, width and height");
}

void movement_lead_helper() {
    auto p = steady_presenter();
    const Rect intent{300, 100, 1000, 562.5f};
    p.motion.valid = true;
    for (float velocity : {75.0f, 90.0f, std::numeric_limits<float>::quiet_NaN()}) {
        p.motion.velocity_x = velocity;
        require_same_crop(apply_movement_lead(intent, p), intent,
                          "below-ramp or non-finite motion leaves intent intact");
    }
    for (const auto& [velocity, lead] : std::vector<std::pair<float, double>>{{240, 60}, {-165, -20.625}, {900, 120}}) {
        p.motion.velocity_x = velocity;
        require_shifted_intent(apply_movement_lead(intent, p), intent, lead);
    }

    p.motion.valid = false;
    require_same_crop(apply_movement_lead(intent, p), intent, "invalid motion leaves intent intact");
    p.motion.valid = true;
    p.kind = PresenterSubjectKind::Group;
    require_same_crop(apply_movement_lead(intent, p), intent, "Group leaves intent intact");
    p.kind = PresenterSubjectKind::SingleTrack;
    p.subject_box = {};
    require_same_crop(apply_movement_lead(intent, p), intent, "invalid subject box leaves intent intact");
    p.kind = PresenterSubjectKind::None;
    require_same_crop(apply_movement_lead(intent, p), intent, "no subject leaves intent intact");
}

void movement_lead_behaviour() {
    const Size source{1920, 1080};
    constexpr double dt = 1.0 / 30.0;
    for (auto preset : {FramingPreset::Headroom, FramingPreset::Tight}) {
        for (auto kind : {PresenterSubjectKind::SingleTrack, PresenterSubjectKind::Group}) {
            for (float velocity : {-300.0f, 30.0f, 300.0f}) {
                auto settings = steady_settings(preset);
                // Isolate the lead at low speed, where step 6 would widen the configured dead zone.
                if (velocity == 30.0f) {
                    settings.dead_zone = 0.0;
                }
                auto p = steady_presenter();
                p.kind = kind;
                p.motion.valid = true;
                p.motion.velocity_x = velocity;
                CropController moving, invalid;
                for (int i = 0; i < 60; ++i) {
                    const float dx = static_cast<float>(velocity * dt);
                    p.subject_box.x += dx;
                    p.pose_anchor.anchor_x += dx;
                    auto baseline = p;
                    baseline.motion.valid = false;
                    const Rect with_motion = moving.update(source, p, settings, dt);
                    const Rect without_motion = invalid.update(source, baseline, settings, dt);
                    const Rect& intent = invalid.target_diagnostics().intent;
                    if (kind == PresenterSubjectKind::SingleTrack && velocity != 30.0f) {
                        const double lead = std::copysign(std::min(75.0, 0.12 * intent.width), velocity);
                        require_shifted_intent(moving.target_diagnostics().intent, intent, lead);
                    } else {
                        require_same_crop(moving.target_diagnostics().intent, intent, "slow or Group intent unchanged");
                        require_same_crop(moving.target_crop(), invalid.target_crop(),
                                          "slow or Group target unchanged");
                        require_same_crop(with_motion, without_motion, "slow or Group crop unchanged");
                    }
                }
            }
        }
    }
}

void still_horizontal_dead_zone_behaviour() {
    const Size source{1920, 1080};
    const auto settings = steady_settings();
    constexpr double dt = 1.0 / 30.0;
    for (bool vertical : {false, true}) {
        CropController still, invalid;
        auto p = steady_presenter();
        p.motion.valid = true;
        auto baseline = p;
        baseline.motion.valid = false;
        for (int i = 0; i < 1200; ++i) {
            still.update(source, p, settings, dt);
            invalid.update(source, baseline, settings, dt);
        }
        const float initial_x = still.current_crop().center_x();
        const float baseline_x = invalid.current_crop().center_x();
        const float displacement = still.current_crop().width * .045f;
        if (vertical) {
            p.subject_box.y += displacement;
            p.pose_anchor.estimated_head_top += displacement;
        } else {
            p.subject_box.x += displacement;
            p.pose_anchor.anchor_x += displacement;
        }
        baseline = p;
        baseline.motion.valid = false;
        for (int i = 0; i < 120; ++i) {
            const auto crop = still.update(source, p, settings, dt);
            const auto base = invalid.update(source, baseline, settings, dt);
            if (vertical) {
                require_same_crop(crop, base, "vertical-only crops preserve motion-invalid path");
                require_same_crop(still.target_crop(), invalid.target_crop(), "vertical-only targets unchanged");
            } else {
                require_near(crop.center_x(), initial_x, .001f, "still horizontal displacement stays in dead zone");
            }
        }
        if (!vertical)
            require(invalid.current_crop().center_x() - baseline_x > 5, "configured horizontal width follows >5 px");
    }

    for (auto kind : {PresenterSubjectKind::SingleTrack, PresenterSubjectKind::Group}) {
        for (float velocity : {-600.0f, -150.0f, 150.0f, 600.0f}) {
            CropController moving, invalid;
            auto p = steady_presenter();
            p.kind = kind;
            p.motion.valid = true;
            p.motion.velocity_x = velocity;
            for (int i = 0; i < 300; ++i) {
                // Include a settled interval, followed by horizontal and vertical changes.
                if (i >= 180) {
                    p.subject_box.x += velocity > 0 ? 1.0f : -1.0f;
                    p.subject_box.y += i % 2 ? .25f : -.25f;
                    p.pose_anchor.anchor_x += velocity > 0 ? 1.0f : -1.0f;
                }
                // Group must keep the configured width even while still.
                if (kind == PresenterSubjectKind::Group)
                    p.motion.velocity_x = 0;
                auto baseline = p;
                baseline.motion.valid = false;
                const Rect crop = moving.update(source, p, settings, dt);
                const Rect base = invalid.update(source, baseline, settings, dt);
                require(horizontal_dead_zone_width(p, settings.dead_zone) == settings.dead_zone,
                        "moving or Group retains the configured horizontal dead zone");
                if (kind == PresenterSubjectKind::Group) {
                    require_same_crop(crop, base, "Group crops unchanged");
                    require_same_crop(moving.target_crop(), invalid.target_crop(), "Group targets unchanged");
                } else {
                    const Rect& intent = invalid.target_diagnostics().intent;
                    const double speed = std::fabs(static_cast<double>(velocity));
                    // At 150 px/s the ramp parameter is 0.4, giving a gain of 0.352. At 600 px/s the gain is 1.
                    const double gain = speed == 150.0 ? 0.352 : 1.0;
                    const double lead = std::copysign(std::min(speed * 0.25, 0.12 * intent.width) * gain, velocity);
                    require_shifted_intent(moving.target_diagnostics().intent, intent, lead);
                }
            }
        }
    }
    std::cout << "Still horizontal dead zone: widths, still x, vertical, moving +/- and Group passed\n";
}

bool cleared(const CropSteadyState& s) {
    return !s.has_key && !s.has_offsets && !s.has_held && s.key == 0 && s.offset_x == 0 && s.shoulder_ratio == 0 &&
           s.weight == 0 && s.since == 0 && s.held_width == 0 && !s.front_seen;
}
void steady_reference_hold_ramp_and_hysteresis() {
    const Size source{1920, 1080};
    const double dt = 1.0 / 30;
    auto p = steady_presenter();
    auto s = steady_settings();
    CropController c;
    c.update(source, p, s, dt);
    require(c.target_diagnostics().branch == CropTargetBranch::Pose && std::abs(c.steady_state().weight - dt) < 1e-12,
            "reference ramp starts at one step");
    for (int i = 0; i < 40; ++i)
        c.update(source, p, s, dt);
    require(c.steady_state().weight == 1, "reference ramp reaches one");
    const Rect held = c.target_diagnostics().intent;
    p.pose_usable = false;
    for (int i = 0; i < 297; ++i)
        c.update(source, p, s, dt);
    require(c.steady_state().weight == 1 && c.target_diagnostics().branch == CropTargetBranch::Pose &&
                replay_rect_equal(c.target_diagnostics().intent, held),
            "9.9 second dropout holds geometry");
    c.update(source, p, s, 0.1);
    require(c.steady_state().weight == 1, "hold includes exactly ten seconds");
    c.update(source, p, s, 0.25);
    require(std::abs(c.steady_state().weight - .75) < 1e-9, "release starts strictly after hold");
    c.update(source, p, s, 0.75);
    CropController box;
    box.update(source, p, s, dt);
    require(c.steady_state().weight == 0 && !c.steady_state().has_held &&
                c.target_diagnostics().branch == CropTargetBranch::Box &&
                replay_rect_equal(c.target_diagnostics().intent, box.target_diagnostics().intent),
            "one second release returns to exact box intent");
    p = steady_presenter();
    CropController zoom;
    for (int i = 0; i < 60; ++i)
        zoom.update(source, p, s, dt);
    const float sw = std::max(p.subject_box.width, p.pose_anchor.shoulder_width * 1.9f);
    const float sh = std::max(p.subject_box.height * .60f, sw * 1.35f);
    const double desired = static_cast<double>(sh * 1.95f * source.aspect());
    require(std::abs(zoom.steady_state().held_width - desired * 1.10) < .01,
            "ramp-in leaves held width at top of band");
    p.pose_anchor.shoulder_width = 216;
    zoom.update(source, p, s, 100);
    require_near(zoom.target_diagnostics().intent.width, 1920, .01f, "zoom widens at once");
    require(std::abs(zoom.steady_state().held_width - 1920) < .01, "held widens to desired, not lower band");
    p.pose_anchor.shoulder_width *= .96f;
    for (int i = 0; i < 90; ++i)
        zoom.update(source, p, s, dt);
    require(std::abs(zoom.steady_state().held_width - 1920) < .5 &&
                std::abs(zoom.target_diagnostics().intent.width - zoom.steady_state().held_width) < .01,
            "small tightening holds inside band");
    p = steady_presenter();
    zoom.update(source, p, s, 100);
    require(std::abs(zoom.steady_state().held_width - desired * 1.10) < .01,
            "large tightening follows top of ten-percent band");
}
void steady_size_tracks_facing_shoulder_to_height_ratio() {
    const Size source{1920, 1080};
    const auto with_facing = [](PoseFacing facing, Rect box, float shoulder_width) {
        auto p = steady_presenter();
        p.subject_box = box;
        p.pose_anchor.anchor_x = box.center_x();
        p.pose_anchor.shoulder_width = shoulder_width;
        p.pose_anchor.body.derived = true;
        p.pose_anchor.body.facing = facing;
        return p;
    };
    const auto facing = with_facing(PoseFacing::Front, {800, 260, 300, 700}, 180);
    const auto turned = with_facing(PoseFacing::Right, {820, 260, 200, 700}, 50);
    for (const auto preset : {FramingPreset::Headroom, FramingPreset::Tight}) {
        CropController c;
        const auto settings = steady_settings(preset);
        for (int i = 0; i < 60; ++i)
            c.update(source, facing, settings, 1.0 / 30);
        const double ratio = c.steady_state().shoulder_ratio;
        const float width = c.target_diagnostics().intent.width;
        require(c.steady_state().front_seen && std::abs(ratio - 180.0 / 700.0) < 1e-9,
                "facing shoulder ratio uses box height");
        for (int i = 0; i < 60; ++i)
            c.update(source, turned, settings, 1.0 / 30);
        require(c.steady_state().shoulder_ratio == ratio, "turning keeps the last facing shoulder ratio");
        require_near(c.target_diagnostics().intent.width, width, .002f, "turning preserves intent width");
        c.update(source, facing, settings, 1.0 / 30);
        require(c.steady_state().shoulder_ratio == ratio, "facing again keeps the same observed ratio");
        require_near(c.target_diagnostics().intent.width, width, .002f, "facing again preserves intent width");
    }

    CropController c;
    const auto settings = steady_settings();
    c.update(source, turned, settings, 1.0 / 30);
    require(std::abs(c.steady_state().shoulder_ratio - 50.0 / 700.0) < 1e-9, "first turned observation sets size");
    auto wider_turn = turned;
    wider_turn.pose_anchor.shoulder_width = 70;
    for (int i = 0; i < 240; ++i)
        c.update(source, wider_turn, settings, 1.0 / 30);
    const double before_front = c.steady_state().shoulder_ratio;
    require(!c.steady_state().front_seen && std::abs(before_front - 70.0 / 700.0) < 1e-6,
            "turned rows update size before the first facing row");

    auto underived = facing;
    underived.pose_anchor.body.derived = false;
    underived.pose_anchor.shoulder_width = 70;
    c.update(source, underived, settings, .1);
    require(!c.steady_state().front_seen, "Front requires a derived body");
    c.update(source, facing, settings, .1);
    require(c.steady_state().front_seen && c.steady_state().shoulder_ratio > before_front &&
                c.steady_state().shoulder_ratio < 180.0 / 700.0,
            "first facing row starts tracking the facing observation");

    auto distant = with_facing(PoseFacing::Front, {880, 450, 150, 350}, 90);
    for (int i = 0; i < 240; ++i)
        c.update(source, distant, settings, 1.0 / 30);
    const double distant_ratio = c.steady_state().shoulder_ratio;
    require(std::abs(distant_ratio - 90.0 / 350.0) < 1e-6, "facing ratio follows a changed distance");
    auto distant_turn = with_facing(PoseFacing::Left, {900, 450, 100, 350}, 20);
    c.update(source, distant_turn, settings, 1.0);
    require(c.steady_state().shoulder_ratio == distant_ratio, "distant turn preserves facing ratio");
    distant_turn.track_id = 2;
    c.update(source, distant_turn, settings, 1.0 / 30);
    require(!c.steady_state().front_seen && std::abs(c.steady_state().shoulder_ratio - 20.0 / 350.0) < 1e-9,
            "track change restarts size at the new track's first observation");
}

void steady_clearing_dt_tight_and_restore() {
    const Size source{1920, 1080};
    const Rect full{0, 0, 1920, 1080};
    auto p = steady_presenter();
    auto s = steady_settings();
    const CropSteadyState mature{true, 1, true, 1.0 / 30, 180.0 / 700.0, 1, 0, true, 1760, true};
    for (int event = 0; event < 7; ++event) {
        CropController c;
        c.restore(full, full, mature);
        auto subject = p;
        auto settings = s;
        auto geometry = source;
        if (event == 0)
            c.reset();
        if (event == 1)
            geometry = {};
        if (event == 2)
            subject.subject_box = {};
        if (event == 3)
            settings.framing_preset = FramingPreset::Balanced;
        if (event == 4)
            settings.framing_preset = FramingPreset::FullBody;
        if (event == 5)
            subject.kind = PresenterSubjectKind::Group;
        if (event == 6)
            subject.kind = PresenterSubjectKind::None;
        if (event != 0)
            c.update(geometry, subject, settings, .1);
        require(cleared(c.steady_state()), "every steady clearing event");
    }
    CropController changed;
    changed.restore(full, full, mature);
    p.track_id = 2;
    changed.update(source, p, s, 1.0 / 30);
    require(changed.steady_state().has_key && changed.steady_state().key == 2 &&
                std::abs(changed.steady_state().weight - 1.0 / 30) < 1e-12,
            "track change clears then continues");
    p = steady_presenter();
    for (double dt : {0.0, -.5}) {
        CropController c;
        c.update(source, p, s, dt);
        require(c.steady_state().weight == 0 && c.steady_state().since == 0 && !c.steady_state().has_held &&
                    c.target_diagnostics().branch == CropTargetBranch::Box,
                "nonpositive dt does not ramp");
        c.restore(full, full, mature);
        auto absent = p;
        absent.pose_usable = false;
        c.update(source, absent, s, dt);
        require(c.steady_state().weight == 1 && c.steady_state().since == 0, "nonpositive dt does not age hold");
    }
    auto tight = steady_settings(FramingPreset::Tight);
    CropController a, b;
    auto no_held = mature;
    no_held.has_held = false;
    no_held.held_width = 0;
    a.restore(full, full, no_held);
    b.restore(full, full, no_held);
    auto other = p;
    other.pose_anchor.estimated_head_top = 950;
    a.update(source, p, tight, 0);
    b.update(source, other, tight, 0);
    require(replay_rect_equal(a.target_diagnostics().intent, b.target_diagnostics().intent),
            "anchor head top is never used");
    require_near((p.subject_box.y - a.target_diagnostics().intent.y) / a.target_diagnostics().intent.height, .08f,
                 1e-4f, "Tight minimum headroom follows the box top");
    CropController continuing;
    p.pose_anchor.body.derived = true;
    p.pose_anchor.body.facing = PoseFacing::Front;
    for (int i = 0; i < 24; ++i)
        continuing.update(source, p, s, 1.0 / 30);
    CropController restored;
    restored.restore(continuing.current_crop(), continuing.target_crop(), continuing.steady_state());
    require(restored.steady_state().front_seen, "restore round-trips the facing flag");
    other.pose_usable = false;
    continuing.update(source, other, s, .123456789);
    restored.update(source, other, s, .123456789);
    require(replay_rect_equal(restored.current_crop(), continuing.current_crop()) &&
                replay_rect_equal(restored.target_crop(), continuing.target_crop()) &&
                restored.steady_state().held_width == continuing.steady_state().held_width &&
                restored.steady_state().weight == continuing.steady_state().weight,
            "restore copies all state needed by subsequent update");
    auto zero = mature;
    zero.weight = 0;
    zero.held_width = 1800;
    CropController weight_zero, box;
    weight_zero.restore(full, full, zero);
    box.restore(full, full, {});
    p.pose_usable = false;
    weight_zero.update(source, p, s, 0);
    box.update(source, p, s, 0);
    require(weight_zero.target_diagnostics().branch == CropTargetBranch::Box &&
                replay_rect_equal(weight_zero.target_diagnostics().intent, box.target_diagnostics().intent) &&
                !weight_zero.steady_state().has_held,
            "zero weight bypasses all hysteresis");
}
void pose_never_usable_matches_base_box_bitwise() {
    std::mt19937 rng(1702);
    std::uniform_real_distribution<float> random(0, 1);
    constexpr std::array<FramingPreset, 4> presets{FramingPreset::Headroom, FramingPreset::Tight,
                                                   FramingPreset::Balanced, FramingPreset::FullBody};
    for (const auto preset : presets) {
        CropController actual;
        reference::CropController base;
        for (int i = 0; i < 2000; ++i) {
            if (i % 137 == 0) {
                actual.reset();
                base.reset();
            }
            Size source{640 + random(rng) * 3200, 360 + random(rng) * 1800};
            if (i % 71 == 0)
                source = {};
            std::vector<PersonTrack> tracks;
            if (i % 11)
                tracks.push_back(track(i % 5, {random(rng) * 1600 - 100, random(rng) * 700 - 50, 20 + random(rng) * 500,
                                               50 + random(rng) * 1000}));
            auto settings = default_settings();
            settings.framing_preset = preset;
            settings.pose_framing_mode = PoseFramingMode::Off;
            settings.min_zoom = random(rng) * 3;
            settings.max_zoom = 1 + random(rng) * 5;
            settings.dead_zone = random(rng) * .5;
            settings.tracking_speed = random(rng);
            const double dt = i % 29 == 0 ? -.1 : static_cast<double>(random(rng) * .25);
            const auto presenter = make_presenter_state(tracks, settings.tracking_mode, PoseFramingMode::Off, nullptr);
            const Rect got = actual.update(source, presenter, settings, dt);
            const Rect want = base.update(source, tracks, settings, dt, nullptr);
            const auto same = [](const Rect& x, const Rect& y) { return std::memcmp(&x, &y, sizeof(Rect)) == 0; };
            require(same(got, want) && same(actual.target_crop(), base.target_crop()),
                    "pose-off BASE bitwise box path");
        }
    }
    std::cout << "Pose-never-usable BASE differential: 8000 ticks, differences: 0, presets: 4\n";
}

// Fixed-sequence intents and state from a pinned reference implementation.
// Tight's expected headroom shift is applied separately below.
struct SteadyGolden {
    Rect intent;
    CropSteadyState state;
};
void tight_minimum_headroom_preserves_state_and_headroom_preset() {
    const std::array<SteadyGolden, 48> goldens{{
        {{482.03472900390625f, 234.865966796875f, 815.9305419921875f, 458.9609375f},
         {1, 1, 1, 0, 0.271428571428571, 0.125, 0, 1, 815.9305419921875}},
        {{466.32333374023438f, 244.98193359375f, 854.08331298828125f, 480.421875f},
         {1, 1, 1, 0.0082949706348223167, 0.271428571428571, 0.25, 0, 1, 854.08331298828125}},
        {{451.40322875976562f, 255.09788513183594f, 892.23614501953125f, 501.88284301757812f},
         {1, 1, 1, 0.023050070895598559, 0.271428571428571, 0.375, 0, 1, 892.23614501953125}},
        {{435.38525390625f, 265.2138671875f, 930.388916015625f, 523.34375f},
         {1, 1, 1, 0.017951413263343558, 0.271428571428571, 0.5, 0, 1, 930.388916015625}},
        {{420.17947387695312f, 275.329833984375f, 968.54168701171875f, 544.8046875f},
         {1, 1, 1, 0.022275545341552683, 0.271428571428571, 0.625, 0, 1, 968.54168701171875}},
        {{406.13262939453125f, 285.44580078125f, 1006.6944580078125f, 566.265625f},
         {1, 1, 1, 0.033938153424988446, 0.271428571428571, 0.75, 0, 1, 1006.6944580078125}},
        {{389.64666748046875f, 295.56173706054688f, 1044.8472900390625f, 587.72662353515625f},
         {1, 1, 1, 0.026431060463378484, 0.271428571428571, 0.875, 0, 1, 1044.8472900390625}},
        {{374.582763671875f, 305.677734375f, 1083.0f, 609.1875f},
         {1, 1, 1, 0.028879501221109129, 0.271428571428571, 1, 0, 1, 1083}},
        {{343.512394161243f, 307.67775f, 1083.0f, 609.1875f},
         {1, 1, 1, 0.043726502990856515, 0.252468638548978, 1, 0, 1, 1083}},
        {{365.044040188963f, 308.515847399879f, 1043.27683418389f, 586.84321922844f},
         {1, 1, 1, 0.034054234770253183, 0.237702627975369, 1, 0, 1, 1043.27683418389}},
        {{376.773193359375f, 310.02999877929688f, 1026.666748046875f, 577.50006103515625f},
         {1, 1, 1, 0.037139027118543208, 0.226202847377801, 1, 0, 1, 1026.6667785644531}},
        {{381.5634765625f, 312.02999877929688f, 1026.666748046875f, 577.50006103515625f},
         {1, 1, 1, 0.050159028227576723, 0.217246809243266, 1, 0, 1, 1026.6667785644531}},
        {{456.37127685546875f, 309.739990234375f, 880.0f, 495.0f},
         {1, 1, 1, 0.039063890461737451, 0.217118482159616, 1, 0, 1, 880.00000000000011}},
        {{459.64306640625f, 311.739990234375f, 880.0f, 495.0f},
         {1, 1, 1, 0.041040550893989274, 0.217018540926379, 1, 0, 1, 880.00000000000011}},
        {{462.64306640625f, 313.739990234375f, 880.0f, 495.0f},
         {1, 1, 1, 0.041040550893989274, 0.217018540926379, 1, 0.125, 1, 880.00000000000011}},
        {{465.64306640625f, 315.739990234375f, 880.0f, 495.0f},
         {1, 1, 1, 0.041040550893989274, 0.217018540926379, 1, 0.25, 1, 880.00000000000011}},
        {{468.64306640625f, 317.739990234375f, 880.0f, 495.0f},
         {1, 1, 1, 0.041040550893989274, 0.217018540926379, 1, 0.375, 1, 880.00000000000011}},
        {{471.64306640625f, 319.739990234375f, 880.0f, 495.0f},
         {1, 1, 1, 0.041040550893989274, 0.217018540926379, 1, 0.5, 1, 880.00000000000011}},
        {{474.64306640625f, 321.739990234375f, 880.0f, 495.0f},
         {1, 1, 1, 0.041040550893989274, 0.217018540926379, 1, 0.625, 1, 880.00000000000011}},
        {{578.6666259765625f, 269.5f, 666.66668701171875f, 375.0f},
         {1, 1, 1, 0.041040550893989274, 0.217018540926379, 0, 11.125, 0, 0}},
        {{574.24761962890625f, 277.98748779296875f, 683.3333740234375f, 384.37503051757812f},
         {1, 1, 1, 0.053197537999065826, 0.216940706615673, 0.125, 0, 1, 683.3333740234375}},
        {{569.42413330078125f, 6.850006103515625f, 700.0f, 393.75f},
         {1, 1, 1, 0.041430284251143285, 0.216880089193546, 0.25, 0, 1, 700}},
        {{580.1583251953125f, 281.98748779296875f, 683.3333740234375f, 384.37503051757812f},
         {1, 2, 1, 0.048000000000000001, 0.216666666666667, 0.125, 0, 1, 683.3333740234375}},
        {{576.01495361328125f, 290.47500610351562f, 700.0f, 393.75f},
         {1, 2, 1, 0.058617562412572571, 0.216666666666667, 0.25, 0, 1, 700}},
        {{5.65740966796875f, 16.2083740234375f, 1891.1851806640625f, 1063.7916259765625f},
         {1, 1, 1, 0, 0.271428571428571, 0.125, 0, 1, 1891.1851806640625}},
        {{0.0f, 16.2083740234375f, 1891.1851806640625f, 1063.7916259765625f},
         {1, 1, 1, 0.0082949706348223167, 0.271428571428571, 0.25, 0, 1, 1891.1851806640625}},
        {{0.0f, 16.2083740234375f, 1891.1851806640625f, 1063.7916259765625f},
         {1, 1, 1, 0.023050070895598559, 0.271428571428571, 0.375, 0, 1, 1891.1851806640625}},
        {{0.0f, 16.2083740234375f, 1891.1851806640625f, 1063.7916259765625f},
         {1, 1, 1, 0.017951413263343558, 0.271428571428571, 0.5, 0, 1, 1891.1851806640625}},
        {{0.0f, 16.2083740234375f, 1891.1851806640625f, 1063.7916259765625f},
         {1, 1, 1, 0.022275545341552683, 0.271428571428571, 0.625, 0, 1, 1891.1851806640625}},
        {{0.0f, 16.2083740234375f, 1891.1851806640625f, 1063.7916259765625f},
         {1, 1, 1, 0.033938153424988446, 0.271428571428571, 0.75, 0, 1, 1891.1851806640625}},
        {{0.0f, 16.804931640625f, 1890.1246337890625f, 1063.195068359375f},
         {1, 1, 1, 0.026431060463378484, 0.271428571428571, 0.875, 0, 1, 1890.1246826171875}},
        {{0.0f, 34.6341552734375f, 1858.42822265625f, 1045.3658447265625f},
         {1, 1, 1, 0.028879501221109129, 0.271428571428571, 1, 0, 1, 1858.4281127929689}},
        {{20.706207579902f, 107.655540095991f, 1728.61237316268f, 972.344459904009f},
         {1, 1, 1, 0.043726502990856515, 0.252468638548978, 1, 0, 1, 1728.61237316268}},
        {{72.9265266174734f, 164.524578003634f, 1627.51186132687f, 915.475421996366f},
         {1, 1, 1, 0.034054234770253183, 0.237702627975369, 1, 0, 1, 1627.51186132687}},
        {{89.30645751953125f, 179.099853515625f, 1601.6002197265625f, 900.900146484375f},
         {1, 1, 1, 0.037139027118543208, 0.226202847377801, 1, 0, 1, 1601.6001342773438}},
        {{94.09674072265625f, 179.099853515625f, 1601.6002197265625f, 900.900146484375f},
         {1, 1, 1, 0.050159028227576723, 0.217246809243266, 1, 0, 1, 1601.6001342773438}},
        {{209.97119140625f, 206.77999877929688f, 1372.800048828125f, 772.20001220703125f},
         {1, 1, 1, 0.039063890461737451, 0.217118482159616, 1, 0, 1, 1372.8000000000002}},
        {{213.2430419921875f, 208.77999877929688f, 1372.800048828125f, 772.20001220703125f},
         {1, 1, 1, 0.041040550893989274, 0.217018540926379, 1, 0, 1, 1372.8000000000002}},
        {{216.2430419921875f, 210.77999877929688f, 1372.800048828125f, 772.20001220703125f},
         {1, 1, 1, 0.041040550893989274, 0.217018540926379, 1, 0.125, 1, 1372.8000000000002}},
        {{219.2430419921875f, 212.77999877929688f, 1372.800048828125f, 772.20001220703125f},
         {1, 1, 1, 0.041040550893989274, 0.217018540926379, 1, 0.25, 1, 1372.8000000000002}},
        {{222.2430419921875f, 214.77999877929688f, 1372.800048828125f, 772.20001220703125f},
         {1, 1, 1, 0.041040550893989274, 0.217018540926379, 1, 0.375, 1, 1372.8000000000002}},
        {{225.2430419921875f, 216.77999877929688f, 1372.800048828125f, 772.20001220703125f},
         {1, 1, 1, 0.041040550893989274, 0.217018540926379, 1, 0.5, 1, 1372.8000000000002}},
        {{228.2430419921875f, 218.77999877929688f, 1372.800048828125f, 772.20001220703125f},
         {1, 1, 1, 0.041040550893989274, 0.217018540926379, 1, 0.625, 1, 1372.8000000000002}},
        {{0.0f, 0.0f, 1920.0f, 1080.0f}, {1, 1, 1, 0.041040550893989274, 0.217018540926379, 0, 11.125, 0, 0}},
        {{37.289306640625f, 28.7249755859375f, 1836.0f, 1032.75f},
         {1, 1, 1, 0.053197537999065826, 0.216940706615673, 0.125, 0, 1, 1836}},
        {{32.9241943359375f, 0.0f, 1836.0f, 1032.75f},
         {1, 1, 1, 0.041430284251143285, 0.216880089193546, 0.25, 0, 1, 1836}},
        {{37.95001220703125f, 29.2249755859375f, 1836.0f, 1032.75f},
         {1, 2, 1, 0.048000000000000001, 0.216666666666667, 0.125, 0, 1, 1836}},
        {{35.0150146484375f, 47.10516357421875f, 1836.0f, 1032.75f},
         {1, 2, 1, 0.058617562412572571, 0.216666666666667, 0.25, 0, 1, 1836}},
    }};
    // These goldens come from MSVC; offline replays check exact Windows identity.
    const auto compare = [](size_t row, const std::string& member, double actual, double expected, double tolerance) {
        if (tolerance == 0 ? actual == expected : std::fabs(actual - expected) <= tolerance)
            return;
        std::cerr.precision(17);
        std::cerr << "golden row=" << row << " member=" << member << " actual=" << actual << " expected=" << expected
                  << '\n';
        throw std::runtime_error("golden mismatch at row=" + std::to_string(row) + " member=" + member);
    };
    const auto compare_intent = [&](size_t row, const std::string& member, const Rect& actual, const Rect& expected) {
        compare(row, member + ".x", actual.x, expected.x, .002);
        compare(row, member + ".y", actual.y, expected.y, .002);
        compare(row, member + ".width", actual.width, expected.width, .002);
        compare(row, member + ".height", actual.height, expected.height, .002);
    };
    size_t moved = 0, bounded = 0, hysteresis = 0, box_rows = 0;
    for (size_t preset = 0; preset < 2; ++preset) {
        CropController c;
        auto s = default_settings();
        s.framing_preset = preset == 0 ? FramingPreset::Tight : FramingPreset::Headroom;
        s.max_zoom = 3.2;
        s.tracking_speed = .62;
        for (int i = 0; i < 24; ++i) {
            PresenterState p;
            p.kind = PresenterSubjectKind::SingleTrack;
            p.track_id = i < 22 ? 1 : 2;
            p.subject_box = {float(730 + i * 3), float(i == 21 ? 4 : 260 + i * 2), float(i < 8 ? 320 : 250),
                             float(i < 12 ? 700 : 600)};
            p.pose_usable = i < 14 || i >= 20;
            p.pose_anchor.valid = true;
            p.pose_anchor.anchor_x = p.subject_box.center_x() + float(i % 3 * 12);
            p.pose_anchor.shoulder_width = float(i < 8 ? 190 : 130);
            p.pose_anchor.estimated_head_top = 900; // Deliberately differs from the box top.
            c.update({1920, 1080}, p, s, i == 19 ? 10.5 : .125);
            const auto& expected = goldens[preset * 24 + i];
            const auto& a = c.steady_state();
            const auto& b = expected.state;
            const size_t row = preset * 24 + static_cast<size_t>(i);
            compare(row, "has_key", a.has_key, b.has_key, 0);
            compare(row, "key", a.key, b.key, 0);
            compare(row, "has_offsets", a.has_offsets, b.has_offsets, 0);
            compare(row, "has_held", a.has_held, b.has_held, 0);
            compare(row, "offset_x", a.offset_x, b.offset_x, 1e-9);
            compare(row, "shoulder_ratio", a.shoulder_ratio, b.shoulder_ratio, 1e-9);
            compare(row, "weight", a.weight, b.weight, 1e-12);
            compare(row, "since", a.since, b.since, 1e-12);
            compare(row, "held_width", a.held_width, b.held_width, 1e-3);
            const auto actual = c.target_diagnostics().intent;
            if (preset == 1) {
                compare_intent(row, "Headroom.intent", actual, expected.intent);
                continue;
            }
            auto want = expected.intent;
            const bool pose = a.weight > 0 && a.has_offsets;
            if (pose && p.subject_box.y - want.y < .08 * want.height) {
                want.y = std::max(0.0f, static_cast<float>(p.subject_box.y - .08 * want.height));
                ++moved;
                if (want.y == 0)
                    ++bounded;
            }
            require_near(actual.x, want.x, .002f, "Tight preserves x after hysteresis");
            require_near(actual.width, want.width, .002f, "Tight preserves width after hysteresis");
            require_near(actual.height, want.height, .002f, "Tight preserves height after hysteresis");
            require_near(actual.y, want.y, .002f, "step 5 uses box top after hysteresis and bounds");
            if (pose && a.weight == 1 && actual.y > 0)
                require_near((p.subject_box.y - actual.y) / actual.height, .08f, 1e-4f,
                             "mature Tight intent has exactly eight percent box headroom");
            if (!pose) {
                ++box_rows;
                compare_intent(row, "Tight.box.intent", actual, expected.intent);
            }
            hysteresis += a.has_held && i >= 8 && a.weight > 0;
        }
    }
    require(moved && bounded && hysteresis && box_rows, "minimum-headroom coverage includes bounds, hold and box");
    std::cout << "Tight headroom goldens: moved=" << moved << ", bounded=" << bounded << ", hysteresis=" << hysteresis
              << ", box=" << box_rows << "; Headroom reference intents: 24, state differences: 0\n";
}

constexpr Size paused_original_source{1920.0f, 1080.0f};
constexpr Size paused_smaller_source{1280.0f, 720.0f};
constexpr Rect paused_original_crop{1000.0f, 300.0f, 900.0f, 506.25f};
constexpr double paused_tick = 1.0 / 60.0;
constexpr float paused_tolerance = 1e-3f;

void require_paused_crop_in_bounds(const Rect& crop, const Size& source) {
    require(crop.valid() && crop.x >= -paused_tolerance && crop.y >= -paused_tolerance &&
                crop.right() <= source.width + paused_tolerance && crop.bottom() <= source.height + paused_tolerance,
            "crop fits the source bounds");
}

void paused_crop_stays_bit_identical_at_original_size() {
    CropController controller;
    const auto settings = default_settings();
    const auto presenter = make_presenter_state({track(1, {900.0f, 420.0f, 80.0f, 220.0f})}, settings.tracking_mode,
                                                settings.pose_framing_mode, nullptr);
    const Rect tracking =
        controller.update(paused_original_source, presenter, settings, paused_tick, FramingState::Tracking);
    require(tracking.width < paused_original_source.width, "A1 holds a zoomed Tracking crop");
    for (int tick = 0; tick < 10; ++tick) {
        const Rect held =
            controller.update(paused_original_source, presenter, settings, paused_tick, FramingState::Paused);
        require(std::memcmp(&held, &tracking, sizeof(Rect)) == 0, "A1 keeps the Tracking crop bit-identical");
    }
}

void paused_crop_refits_at_smaller_size() {
    CropController controller;
    const auto settings = default_settings();
    controller.restore(paused_original_crop, paused_original_crop, {});
    controller.update(paused_original_source, {}, settings, paused_tick, FramingState::Paused);
    const Rect refitted = controller.update(paused_smaller_source, {}, settings, paused_tick, FramingState::Paused);
    std::cout << "A2 refitted crop: (" << std::to_string(refitted.x) << ", " << std::to_string(refitted.y) << ", "
              << std::to_string(refitted.width) << ", " << std::to_string(refitted.height) << ")\n";
    require(refitted.finite(), "A2 refit is finite");
    require_near(refitted.x, 380.0f, paused_tolerance, "A2 refitted x");
    require_near(refitted.y, 213.75f, paused_tolerance, "A2 refitted y");
    require_near(refitted.width, 900.0f, paused_tolerance, "A2 refitted width");
    require_near(refitted.height, 506.25f, paused_tolerance, "A2 refitted height");
    require_paused_crop_in_bounds(refitted, paused_smaller_source);
    require_near(refitted.width / refitted.height, 16.0f / 9.0f, paused_tolerance, "A2 refitted aspect");
    for (int tick = 0; tick < 10; ++tick) {
        const Rect held = controller.update(paused_smaller_source, {}, settings, paused_tick, FramingState::Paused);
        require(std::memcmp(&held, &refitted, sizeof(Rect)) == 0, "A2 keeps the refitted crop bit-identical");
    }
}

void paused_crop_refits_when_aspect_changes() {
    CropController controller;
    const auto settings = default_settings();
    constexpr Size narrower_source{1440.0f, 1080.0f};
    constexpr Rect held_crop{200.0f, 300.0f, 900.0f, 506.25f};
    require_paused_crop_in_bounds(held_crop, narrower_source);
    controller.restore(held_crop, held_crop, {});
    controller.update(paused_original_source, {}, settings, paused_tick, FramingState::Paused);
    const Rect refitted = controller.update(narrower_source, {}, settings, paused_tick, FramingState::Paused);
    require_paused_crop_in_bounds(refitted, narrower_source);
    require_near(refitted.width / refitted.height, 4.0f / 3.0f, paused_tolerance, "A3 refitted aspect");
}

void paused_crop_stays_bit_identical_at_larger_size() {
    CropController controller;
    const auto settings = default_settings();
    controller.restore(paused_original_crop, paused_original_crop, {});
    const Rect held = controller.update(paused_original_source, {}, settings, paused_tick, FramingState::Paused);
    constexpr Size larger_source{3840.0f, 2160.0f};
    const Rect larger = controller.update(larger_source, {}, settings, paused_tick, FramingState::Paused);
    require(std::memcmp(&larger, &held, sizeof(Rect)) == 0, "A4 keeps the held crop bit-identical");
}

void tracking_resumes_from_the_refitted_paused_crop() {
    CropController controller;
    auto settings = default_settings();
    settings.min_zoom = 2.0;
    settings.max_zoom = 3.0;
    settings.tracking_speed = 1.0;
    controller.restore(paused_original_crop, paused_original_crop, {});
    controller.update(paused_original_source, {}, settings, paused_tick, FramingState::Paused);
    const Rect refitted = controller.update(paused_smaller_source, {}, settings, paused_tick, FramingState::Paused);

    const auto presenter = make_presenter_state({track(1, {350.0f, 200.0f, 80.0f, 220.0f})}, settings.tracking_mode,
                                                settings.pose_framing_mode, nullptr);
    const Rect resumed =
        controller.update(paused_smaller_source, presenter, settings, paused_tick, FramingState::Tracking);
    require_paused_crop_in_bounds(resumed, paused_smaller_source);
    require(resumed.width < refitted.width && resumed.width > paused_smaller_source.width / settings.min_zoom,
            "A5 moves from the refit outside the Tracking zoom band");
    const float center_delta_x = resumed.center_x() - refitted.center_x();
    const float center_delta_y = resumed.center_y() - refitted.center_y();
    const float half_width_delta = (resumed.width - refitted.width) * 0.5f;
    const float half_height_delta = (resumed.height - refitted.height) * 0.5f;
    const float delta =
        std::hypot(std::hypot(center_delta_x, center_delta_y), std::hypot(half_width_delta, half_height_delta));
    require_near(controller.motion_diagnostics().current_delta_px, delta, paused_tolerance,
                 "A5 first Tracking motion starts from the refitted crop");
}

} // namespace

int main() {
    try {
        tight_minimum_headroom_preserves_state_and_headroom_preset();
        still_horizontal_dead_zone_widths();
        still_horizontal_dead_zone_behaviour();
        movement_lead_helper();
        movement_lead_behaviour();
        steady_reference_hold_ramp_and_hysteresis();
        steady_clearing_dt_tight_and_restore();
        steady_size_tracks_facing_shoulder_to_height_ratio();
        pose_never_usable_matches_base_box_bitwise();
        restore_continues_and_target_diagnostics_cover_all_paths();
        crop_stays_in_bounds_and_respects_max_zoom();
        nan_subject_positions_fall_back_to_full_frame();
        crop_eases_back_to_full_frame_without_target();
        min_zoom_one_preserves_full_frame_for_large_tracked_subject();
        min_zoom_keeps_tracked_subject_zoomed_in();
        no_target_return_reaches_full_frame_with_min_zoom();
        min_zoom_clamps_to_max_zoom();
        group_mode_contains_people();
        target_crop_smoothing_helper_limits_one_frame_jump();
        large_target_jump_is_limited_before_rendered_crop_moves();
        dead_zone_holds_center_for_small_motion();
        soft_dead_zone_softens_motion_between_inner_and_outer_zone();
        soft_dead_zone_freezes_inside_inner_zone();
        soft_dead_zone_keeps_outer_target_unchanged();
        soft_dead_zone_applies_per_axis();
        tight_framing_uses_head_and_shoulders_region();
        letterboxed_model_box_maps_to_source_coordinates();
        packed_yuv_odd_trailing_pixel_does_not_require_second_pixel_bytes();
        packed_yuv_even_pixel_pair_still_decodes_both_pixels();
        paused_crop_stays_bit_identical_at_original_size();
        paused_crop_refits_at_smaller_size();
        paused_crop_refits_when_aspect_changes();
        paused_crop_stays_bit_identical_at_larger_size();
        tracking_resumes_from_the_refitted_paused_crop();
    } catch (const std::exception& error) {
        std::cerr << "crop_controller_tests failed: " << error.what() << '\n';
        return 1;
    }

    std::cout << "crop_controller_tests passed\n";
    return 0;
}
