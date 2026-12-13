#include "crop_controller.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace autoframing {
namespace {

constexpr double TAU_S = 0.5;
constexpr double BLEND_S = 1.0;
constexpr double HOLD_S = 10.0;
constexpr double HYST = 0.10;
constexpr double MIN_HEADROOM_TIGHT = 0.08;
constexpr double STILL_DEAD_ZONE_SCALE_X = 2.5;
constexpr double STILL_SPEED_LOW = 0.15;
constexpr double STILL_SPEED_HIGH = 0.50;
constexpr double MAX_DEAD_ZONE = 0.45;
constexpr double LEAD_HORIZON_S = 0.25;
constexpr double LEAD_MAX_SHARE = 0.12;
constexpr double LEAD_SPEED_LOW = 0.30;
constexpr double LEAD_SPEED_HIGH = 0.80;

constexpr double smooth_motion_target_base_response = 4.0;
constexpr double smooth_motion_target_speed_response = 6.0;
constexpr float target_jump_limited_epsilon_px = 1.0f;

struct PresetMargins {
    float width_multiplier;
    float height_multiplier;
    float center_y_offset_boxes;
};

PresetMargins margins_for_preset(FramingPreset preset) {
    switch (preset) {
    case FramingPreset::Tight:
        return {1.25f, 1.25f, -0.03f};
    case FramingPreset::Headroom:
        return {1.70f, 1.95f, -0.18f};
    case FramingPreset::FullBody:
        return {2.15f, 2.15f, 0.02f};
    case FramingPreset::Balanced:
    default:
        return {1.75f, 1.75f, -0.08f};
    }
}

Rect lerp_rect(const Rect& from, const Rect& to, float amount) {
    return {
        from.x + (to.x - from.x) * amount,
        from.y + (to.y - from.y) * amount,
        from.width + (to.width - from.width) * amount,
        from.height + (to.height - from.height) * amount,
    };
}

float smoothstep(float amount) {
    const float t = std::clamp(amount, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float soft_dead_zone_center(float current_center, float target_center, float outer_radius) {
    if (outer_radius <= 0.0f) {
        return target_center;
    }

    constexpr float inner_radius_ratio = 0.45f;
    const float delta = target_center - current_center;
    const float distance = std::fabs(delta);
    const float inner_radius = outer_radius * inner_radius_ratio;

    if (distance <= inner_radius) {
        return current_center;
    }

    if (distance >= outer_radius) {
        return target_center;
    }

    const float influence = smoothstep((distance - inner_radius) / (outer_radius - inner_radius));
    return current_center + delta * influence;
}

Rect focus_region_for_preset(const Rect& subject, FramingPreset preset) {
    if (preset != FramingPreset::Tight || !subject.valid()) {
        return subject;
    }

    return make_centered_rect(subject.center_x(), subject.y + subject.height * 0.28f, subject.width * 1.15f,
                              subject.height * 0.50f);
}

} // namespace

double horizontal_dead_zone_width(const PresenterState& presenter, double dead_zone) {
    if (dead_zone <= 0.0 || presenter.kind != PresenterSubjectKind::SingleTrack || !presenter.subject_box.valid() ||
        !presenter.motion.valid) {
        return dead_zone;
    }

    const double q = std::fabs(static_cast<double>(presenter.motion.velocity_x)) / presenter.subject_box.width;
    if (!std::isfinite(q)) {
        return dead_zone;
    }
    const double t = std::clamp((q - STILL_SPEED_LOW) / (STILL_SPEED_HIGH - STILL_SPEED_LOW), 0.0, 1.0);
    const double still = 1.0 - t * t * (3.0 - 2.0 * t);
    return dead_zone + (std::min(MAX_DEAD_ZONE, dead_zone * STILL_DEAD_ZONE_SCALE_X) - dead_zone) * still;
}

Rect apply_movement_lead(const Rect& intent, const PresenterState& presenter) {
    if (presenter.kind != PresenterSubjectKind::SingleTrack || !presenter.subject_box.valid() ||
        !presenter.motion.valid) {
        return intent;
    }

    const double velocity_x = presenter.motion.velocity_x;
    const double speed = std::fabs(velocity_x);
    const double q = speed / presenter.subject_box.width;
    if (!std::isfinite(q)) {
        return intent;
    }
    const double t = std::clamp((q - LEAD_SPEED_LOW) / (LEAD_SPEED_HIGH - LEAD_SPEED_LOW), 0.0, 1.0);
    const double g = t * t * (3.0 - 2.0 * t);
    if (g <= 0.0) {
        return intent;
    }
    const double lead = std::copysign(std::min(speed * LEAD_HORIZON_S, LEAD_MAX_SHARE * intent.width) * g, velocity_x);
    Rect shifted = intent;
    shifted.x = static_cast<float>(intent.x + lead);
    return shifted;
}

float crop_delta_pixels(const Rect& from, const Rect& to) {
    if (!from.valid() || !to.valid()) {
        return 0.0f;
    }

    const float center_dx = to.center_x() - from.center_x();
    const float center_dy = to.center_y() - from.center_y();
    const float half_width_delta = (to.width - from.width) * 0.5f;
    const float half_height_delta = (to.height - from.height) * 0.5f;
    return std::sqrt(center_dx * center_dx + center_dy * center_dy + half_width_delta * half_width_delta +
                     half_height_delta * half_height_delta);
}

Rect smooth_target_crop(const Rect& previous_target, const Rect& raw_target, double tracking_speed, double dt) {
    if (!previous_target.valid() || !raw_target.valid()) {
        return raw_target;
    }

    const double clamped_speed = std::clamp(tracking_speed, 0.01, 1.0);
    const double response = smooth_motion_target_base_response + clamped_speed * smooth_motion_target_speed_response;
    const float amount = static_cast<float>(std::clamp(1.0 - std::exp(-response * std::max(0.0, dt)), 0.0, 1.0));
    return lerp_rect(previous_target, raw_target, amount);
}

void CropController::reset(FramingState state) {
    if (!retains_crop_on_reset(state)) {
        current_crop_ = {};
        target_crop_ = {};
        has_crop_ = false;
        operator_motion_ = false;
        last_state_ = FramingState::Tracking;
    }
    motion_diagnostics_ = {};
    target_diagnostics_ = {};
    steady_state_ = {};
}

void CropController::restore(const Rect& current, const Rect& target, const CropSteadyState& steady) {
    current_crop_ = current;
    target_crop_ = target;
    has_crop_ = true;
    operator_motion_ = false;
    last_state_ = FramingState::Tracking;
    steady_state_ = steady;
    motion_diagnostics_ = {};
    target_diagnostics_ = {};
}

Rect CropController::update(const Size& source_size, const PresenterState& presenter,
                            const AutoFramingSettings& raw_settings, double dt, FramingState state) {
    if (!source_size.valid()) {
        reset(state);
        return {};
    }

    const AutoFramingSettings settings = sanitize_settings(raw_settings);
    const Rect full = framing_full_crop(source_size);
    const bool tracking = state == FramingState::Tracking;
    const bool has_subject = tracking && presenter.has_subject();
    const double active_min_zoom = has_subject ? settings.min_zoom : 1.0;
    target_diagnostics_ = {};
    if (!has_subject) {
        steady_state_ = {};
    }
    Rect target = full;
    if (tracking) {
        if (has_subject) {
            target = build_target_crop(source_size, presenter, settings, dt, target_diagnostics_.branch);
            target = apply_movement_lead(target, presenter);
        }
        target_diagnostics_.intent = target;
        target = apply_dead_zone(target, horizontal_dead_zone_width(presenter, settings.dead_zone), settings.dead_zone);
        target = enforce_zoom_and_bounds(target, source_size, active_min_zoom, settings.max_zoom);
    }

    const Rect previous_current = current_crop_;
    const Rect previous_target = state == last_state_ ? target_crop_ : previous_current;
    last_state_ = state;
    // A held or wide crop can start outside the presenter's zoom band. Interpolate into it before clamping zoom.
    const auto inside_zoom_band = [&](const Rect& crop) {
        return crop.width >= source_size.width / static_cast<float>(settings.max_zoom) &&
               crop.width <= source_size.width / static_cast<float>(active_min_zoom);
    };
    if (!tracking)
        operator_motion_ = true;
    else if (inside_zoom_band(previous_current) && inside_zoom_band(previous_target))
        operator_motion_ = false;

    const auto bound_motion = [&](const Rect& crop) {
        if (tracking && !operator_motion_)
            return enforce_zoom_and_bounds(crop, source_size, active_min_zoom, settings.max_zoom);
        return enforce_zoom_and_bounds(crop, source_size, 1.0, std::numeric_limits<double>::infinity());
    };

    const auto move = [&](const Rect& raw_target) {
        target_diagnostics_.raw_target = raw_target;
        if (!has_crop_) {
            target_crop_ = raw_target;
            motion_diagnostics_ = {};
            return raw_target;
        }

        target_crop_ = bound_motion(smooth_target_crop(previous_target, raw_target, settings.tracking_speed, dt));
        const double response = settings.tracking_speed * 12.0;
        const float amount = static_cast<float>(std::clamp(1.0 - std::exp(-response * std::max(0.0, dt)), 0.0, 1.0));
        const Rect next = bound_motion(lerp_rect(previous_current, target_crop_, amount));

        motion_diagnostics_.raw_target_delta_px = crop_delta_pixels(previous_target, raw_target);
        motion_diagnostics_.target_delta_px = crop_delta_pixels(previous_target, target_crop_);
        motion_diagnostics_.current_delta_px = crop_delta_pixels(previous_current, next);
        motion_diagnostics_.target_jump_limited = motion_diagnostics_.raw_target_delta_px >
                                                  motion_diagnostics_.target_delta_px + target_jump_limited_epsilon_px;
        return next;
    };

    current_crop_ = framing_crop_step(state, previous_current, full, target, move);
    if (state == FramingState::Paused) {
        constexpr float bounds_tolerance = 0.5f;
        constexpr float aspect_tolerance = 1e-3f;
        const bool fits =
            current_crop_.x >= -bounds_tolerance && current_crop_.y >= -bounds_tolerance &&
            current_crop_.right() <= source_size.width + bounds_tolerance &&
            current_crop_.bottom() <= source_size.height + bounds_tolerance &&
            std::abs((current_crop_.width / current_crop_.height) / source_size.aspect() - 1.0f) <= aspect_tolerance;
        if (!fits)
            current_crop_ =
                enforce_zoom_and_bounds(current_crop_, source_size, 1.0, std::numeric_limits<double>::infinity());
    }
    if (state == FramingState::Wide) {
        target_diagnostics_.intent = full;
    } else if (!tracking) {
        target_crop_ = current_crop_;
        motion_diagnostics_ = {};
        target_diagnostics_.intent = current_crop_;
        target_diagnostics_.raw_target = current_crop_;
    }
    has_crop_ = true;
    return current_crop_;
}

Rect CropController::build_box_target_crop(const Size& source_size, const Rect& subject,
                                           const AutoFramingSettings& settings) const {
    const PresetMargins margins = margins_for_preset(settings.framing_preset);
    const Rect focus_region = focus_region_for_preset(subject, settings.framing_preset);
    Rect target = make_centered_rect(
        focus_region.center_x(), focus_region.center_y() + focus_region.height * margins.center_y_offset_boxes,
        focus_region.width * margins.width_multiplier, focus_region.height * margins.height_multiplier);

    target = preserve_aspect(target, source_size.aspect());
    return enforce_zoom_and_bounds(target, source_size, settings.min_zoom, settings.max_zoom);
}

Rect CropController::build_pose_target_crop(const Size& source_size, const Rect& subject,
                                            const AutoFramingSettings& settings, float anchor_x,
                                            float shoulder_width) const {
    const PresetMargins margins = margins_for_preset(settings.framing_preset);
    const float stable_width = std::max(subject.width, shoulder_width * 1.9f);
    const float stable_height = std::max(subject.height * .60f, stable_width * 1.35f);
    const float center_x = subject.center_x() * .45f + anchor_x * .55f;
    const float headroom = stable_height * (settings.framing_preset == FramingPreset::Headroom ? .28f : .19f);
    const float center_y = subject.y + headroom + stable_height * .5f;
    Rect target = make_centered_rect(center_x, center_y, stable_width * margins.width_multiplier,
                                     stable_height * margins.height_multiplier);
    target = preserve_aspect(target, source_size.aspect());
    return enforce_zoom_and_bounds(target, source_size, settings.min_zoom, settings.max_zoom);
}

Rect CropController::build_target_crop(const Size& source_size, const PresenterState& presenter,
                                       const AutoFramingSettings& settings, double dt, CropTargetBranch& branch) {
    const Rect& subject = presenter.subject_box;
    branch = CropTargetBranch::Box;
    if ((settings.framing_preset != FramingPreset::Headroom && settings.framing_preset != FramingPreset::Tight) ||
        presenter.kind != PresenterSubjectKind::SingleTrack) {
        steady_state_ = {};
        return build_box_target_crop(source_size, subject, settings);
    }
    auto& state = steady_state_;
    const double key = static_cast<double>(presenter.track_id);
    if (!state.has_key || state.key != key) {
        state = {};
        state.has_key = true;
        state.key = key;
    }
    const double center_x = static_cast<double>(subject.x) + static_cast<double>(subject.width) * 0.5;
    const double top = subject.y;
    const double width = subject.width;
    const double height = subject.height;
    const double step = std::max(0.0, dt);
    if (presenter.pose_usable && presenter.pose_anchor.valid) {
        const double offset = (static_cast<double>(presenter.pose_anchor.anchor_x) - center_x) / width;
        const double ratio = static_cast<double>(presenter.pose_anchor.shoulder_width) / height;
        const bool facing =
            presenter.pose_anchor.body.derived && presenter.pose_anchor.body.facing == PoseFacing::Front;
        const bool update_size = facing || !state.front_seen;
        if (!state.has_offsets) {
            state.offset_x = offset;
            state.shoulder_ratio = ratio;
            state.has_offsets = true;
        } else {
            const double amount = 1.0 - std::exp(-step / TAU_S);
            state.offset_x += (offset - state.offset_x) * amount;
            if (update_size)
                state.shoulder_ratio += (ratio - state.shoulder_ratio) * amount;
        }
        state.front_seen = state.front_seen || facing;
        state.since = 0.0;
        state.weight = std::min(1.0, state.weight + step / BLEND_S);
    } else {
        state.since += step;
        if (state.since > HOLD_S) {
            state.weight = std::max(0.0, state.weight - step / BLEND_S);
        }
    }
    const Rect box_target = build_box_target_crop(source_size, subject, settings);
    if (state.weight <= 0.0 || !state.has_offsets) {
        state.has_held = false;
        state.held_width = 0.0;
        return box_target;
    }
    branch = CropTargetBranch::Pose;
    const Rect pose_target =
        build_pose_target_crop(source_size, subject, settings, static_cast<float>(center_x + state.offset_x * width),
                               static_cast<float>(state.shoulder_ratio * height));
    Rect target = pose_target;
    if (state.weight < 1.0) {
        const auto blend = [&](float from, float to) {
            return static_cast<float>(static_cast<double>(from) + (static_cast<double>(to) - from) * state.weight);
        };
        target = {blend(box_target.x, pose_target.x), blend(box_target.y, pose_target.y),
                  blend(box_target.width, pose_target.width), blend(box_target.height, pose_target.height)};
        target = enforce_zoom_and_bounds(target, source_size, settings.min_zoom, settings.max_zoom);
    }
    const double desired = target.width;
    state.held_width = state.has_held ? std::min(std::max(state.held_width, desired), desired * (1.0 + HYST)) : desired;
    state.has_held = true;
    if (state.held_width != desired) {
        const double scale = state.held_width / desired;
        const double cx = static_cast<double>(target.x) + static_cast<double>(target.width) * 0.5;
        target = {static_cast<float>(cx - (cx - target.x) * scale), static_cast<float>(top - (top - target.y) * scale),
                  static_cast<float>(target.width * scale), static_cast<float>(target.height * scale)};
        target = enforce_zoom_and_bounds(target, source_size, settings.min_zoom, settings.max_zoom);
    }
    if (settings.framing_preset == FramingPreset::Tight && top - target.y < MIN_HEADROOM_TIGHT * target.height) {
        target.y = static_cast<float>(top - MIN_HEADROOM_TIGHT * target.height);
        target = enforce_zoom_and_bounds(target, source_size, settings.min_zoom, settings.max_zoom);
    }
    return target;
}

Rect CropController::full_frame_crop(const Size& source_size) const {
    return {0.0f, 0.0f, source_size.width, source_size.height};
}

Rect CropController::preserve_aspect(Rect rect, float aspect) const {
    if (!rect.valid() || aspect <= 0.0f) {
        return rect;
    }

    const float current_aspect = rect.width / rect.height;
    const float center_x = rect.center_x();
    const float center_y = rect.center_y();

    if (current_aspect < aspect) {
        rect.width = rect.height * aspect;
    } else {
        rect.height = rect.width / aspect;
    }

    rect.x = center_x - rect.width * 0.5f;
    rect.y = center_y - rect.height * 0.5f;
    return rect;
}

Rect CropController::enforce_zoom_and_bounds(Rect rect, const Size& source_size, double min_zoom,
                                             double max_zoom) const {
    if (!source_size.valid()) {
        return {};
    }

    if (!rect.valid() || std::isnan(rect.x) || std::isnan(rect.y)) {
        return full_frame_crop(source_size);
    }

    const float aspect = source_size.aspect();
    rect = preserve_aspect(rect, aspect);

    const double clamped_max_zoom = std::max(1.0, max_zoom);
    const double clamped_min_zoom = std::clamp(min_zoom, 1.0, clamped_max_zoom);
    const float min_width = source_size.width / static_cast<float>(clamped_max_zoom);
    const float min_height = source_size.height / static_cast<float>(clamped_max_zoom);
    const float max_width = source_size.width / static_cast<float>(clamped_min_zoom);
    const float max_height = source_size.height / static_cast<float>(clamped_min_zoom);
    float width = std::clamp(rect.width, min_width, max_width);
    float height = width / aspect;

    if (height < min_height) {
        height = min_height;
        width = height * aspect;
    }
    if (height > max_height) {
        height = max_height;
        width = height * aspect;
    }

    if (width > source_size.width) {
        width = source_size.width;
        height = width / aspect;
    }
    if (height > source_size.height) {
        height = source_size.height;
        width = height * aspect;
    }

    rect = make_centered_rect(rect.center_x(), rect.center_y(), width, height);
    return clamp_rect_to_size(rect, source_size);
}

Rect CropController::apply_dead_zone(Rect target, double dead_zone_x, double dead_zone_y) const {
    if (!has_crop_ || dead_zone_x <= 0.0 || !target.valid()) {
        return target;
    }

    const float outer_radius_x = current_crop_.width * static_cast<float>(dead_zone_x) * 0.5f;
    const float outer_radius_y = current_crop_.height * static_cast<float>(dead_zone_y) * 0.5f;
    const float softened_center_x = soft_dead_zone_center(current_crop_.center_x(), target.center_x(), outer_radius_x);
    const float softened_center_y = soft_dead_zone_center(current_crop_.center_y(), target.center_y(), outer_radius_y);
    target.x = softened_center_x - target.width * 0.5f;
    target.y = softened_center_y - target.height * 0.5f;

    return target;
}

} // namespace autoframing
