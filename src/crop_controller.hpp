#pragma once

#include "framing_control.hpp"
#include "geometry.hpp"
#include "presenter_state.hpp"
#include "settings.hpp"
#include <type_traits>

namespace autoframing {

struct CropMotionDiagnostics {
    float raw_target_delta_px = 0.0f;
    float target_delta_px = 0.0f;
    float current_delta_px = 0.0f;
    bool target_jump_limited = false;
};

enum class CropTargetBranch { None, Box, Pose };

struct CropTargetDiagnostics {
    CropTargetBranch branch = CropTargetBranch::None;
    Rect intent;
    Rect raw_target;
};

struct CropSteadyState {
    bool has_key = false;
    double key = 0.0;
    bool has_offsets = false;
    double offset_x = 0.0;
    double shoulder_ratio = 0.0;
    double weight = 0.0;
    double since = 0.0;
    bool has_held = false;
    double held_width = 0.0;
    bool front_seen = false;
};

static_assert(std::is_trivially_copyable_v<CropSteadyState>);

double horizontal_dead_zone_width(const PresenterState& presenter, double dead_zone);
Rect apply_movement_lead(const Rect& intent, const PresenterState& presenter);
float crop_delta_pixels(const Rect& from, const Rect& to);
Rect smooth_target_crop(const Rect& previous_target, const Rect& raw_target, double tracking_speed, double dt);

class CropController {
  public:
    Rect update(const Size& source_size, const PresenterState& presenter, const AutoFramingSettings& settings,
                double dt, FramingState state = FramingState::Tracking);

    Rect current_crop() const { return current_crop_; }
    Rect target_crop() const { return target_crop_; }
    const CropMotionDiagnostics& motion_diagnostics() const { return motion_diagnostics_; }
    const CropTargetDiagnostics& target_diagnostics() const { return target_diagnostics_; }
    const CropSteadyState& steady_state() const { return steady_state_; }
    void restore(const Rect& current, const Rect& target, const CropSteadyState& steady);
    bool has_crop() const { return has_crop_; }
    void reset(FramingState state = FramingState::Tracking);

  private:
    Rect build_target_crop(const Size& source_size, const PresenterState& presenter,
                           const AutoFramingSettings& settings, double dt, CropTargetBranch& branch);
    Rect build_box_target_crop(const Size& source_size, const Rect& subject, const AutoFramingSettings& settings) const;
    Rect build_pose_target_crop(const Size& source_size, const Rect& subject, const AutoFramingSettings& settings,
                                float anchor_x, float shoulder_width) const;
    Rect full_frame_crop(const Size& source_size) const;
    Rect preserve_aspect(Rect rect, float aspect) const;
    Rect enforce_zoom_and_bounds(Rect rect, const Size& source_size, double min_zoom, double max_zoom) const;
    Rect apply_dead_zone(Rect target, double dead_zone_x, double dead_zone_y) const;

    Rect current_crop_;
    Rect target_crop_;
    CropMotionDiagnostics motion_diagnostics_;
    CropTargetDiagnostics target_diagnostics_;
    CropSteadyState steady_state_;
    bool has_crop_ = false;
    bool operator_motion_ = false;
    FramingState last_state_ = FramingState::Tracking;
};

} // namespace autoframing
