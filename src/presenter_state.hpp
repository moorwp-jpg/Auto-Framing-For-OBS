#pragma once

#include "geometry.hpp"
#include "pose.hpp"
#include "settings.hpp"
#include "tracker.hpp"

#include <type_traits>
#include <vector>

namespace autoframing {

inline constexpr float presenter_confidence_weight = 0.65f;
inline constexpr float presenter_area_weight = 0.000001f;

inline float presenter_track_score(const PersonTrack& track) {
    return track.confidence * presenter_confidence_weight + track.box.area() * presenter_area_weight;
}

inline const PersonTrack* select_presenter_track(const std::vector<PersonTrack>& tracks) {
    if (tracks.empty()) {
        return nullptr;
    }
    const PersonTrack* best = &tracks.front();
    for (const PersonTrack& track : tracks) {
        if (presenter_track_score(track) > presenter_track_score(*best)) {
            best = &track;
        }
    }
    return best;
}

enum class PresenterSubjectKind { None, SingleTrack, Group };

struct PresenterEdges {
    bool touches_left = false;
    bool touches_top = false;
    bool touches_right = false;
    bool touches_bottom = false;
};

inline constexpr float presenter_edge_tolerance_px = 2.0f;

inline PresenterEdges presenter_edges(const Rect& box, const Size& source) {
    if (!box.valid() || !box.finite() || !source.valid() || !std::isfinite(source.width) ||
        !std::isfinite(source.height)) {
        return {};
    }
    return {box.left() <= presenter_edge_tolerance_px, box.top() <= presenter_edge_tolerance_px,
            box.right() >= source.width - presenter_edge_tolerance_px,
            box.bottom() >= source.height - presenter_edge_tolerance_px};
}

struct PresenterMotion {
    bool valid = false;
    float velocity_x = 0.0f;
    float velocity_y = 0.0f;
    float velocity_width = 0.0f;
    float velocity_height = 0.0f;
};

inline constexpr double presenter_motion_time_constant_seconds = 0.25;

enum class PresenterPosture { Unknown, Standing, Seated, Crouched };
enum class PresenterScaleSource { None, Shoulders, Torso };

// Fixed from recordings of one person in one room; record-only, not general calibration.
inline constexpr double presenter_standing_knee_drop = 0.585;
inline constexpr double presenter_seated_knee_drop = 0.33;
inline constexpr double presenter_minimum_knee_confidence = 0.5;
inline constexpr double presenter_minimum_torso_px = 20.0;
inline constexpr double presenter_shoulder_to_torso_ratio = 1.57;
inline constexpr double presenter_scale_time_constant_seconds = 0.5;

struct PresenterPostureClassification {
    PresenterPosture posture = PresenterPosture::Unknown;
    double knee_drop = 0.0;
    bool classified = false;
};

inline PresenterPostureClassification classify_presenter_posture(const PoseBodyObservation& body) {
    if (!body.shoulders.visible || !body.hips.visible || !body.knees.visible ||
        !(body.knees.confidence >= presenter_minimum_knee_confidence) ||
        !(body.torso_length >= presenter_minimum_torso_px)) {
        return {};
    }
    const double knee_drop = (static_cast<double>(body.knees.y) - body.hips.y) / body.torso_length;
    if (!std::isfinite(knee_drop)) {
        return {};
    }
    return {knee_drop >= presenter_standing_knee_drop ? PresenterPosture::Standing
            : knee_drop >= presenter_seated_knee_drop ? PresenterPosture::Seated
                                                      : PresenterPosture::Crouched,
            knee_drop, true};
}

struct PresenterBodyEstimate {
    PresenterPosture posture = PresenterPosture::Unknown;
    bool posture_measured = false;
    double knee_drop = 0.0;
    bool scale_valid = false;
    double scale_px = 0.0;
    PresenterScaleSource scale_source = PresenterScaleSource::None;
    double scale_age_ms = 0.0;
    double apparent_extent = 0.0;
};

struct PresenterState {
    PresenterSubjectKind kind = PresenterSubjectKind::None;
    int track_id = -1;
    Rect subject_box;
    PoseFramingAnchor pose_anchor;
    bool pose_usable = false;
    PresenterEdges edges;
    PresenterMotion motion;
    PresenterBodyEstimate body_estimate;

    bool has_subject() const { return subject_box.valid(); }
};

static_assert(std::is_trivially_copyable_v<PresenterBodyEstimate>);
static_assert(std::is_trivially_copyable_v<PresenterState>);

class PresenterBodyEstimator {
  public:
    void reset() {
        track_id_ = -1;
        posture_ = PresenterPosture::Unknown;
        scale_valid_ = false;
        scale_px_ = 0.0;
        scale_age_seconds_ = 0.0;
        scale_source_ = PresenterScaleSource::None;
        has_pose_timestamp_ = false;
        pose_timestamp_ns_ = 0;
    }

    PresenterBodyEstimate update(const PresenterState& state, double dt) {
        if (state.kind != PresenterSubjectKind::SingleTrack || track_id_ != state.track_id) {
            reset();
            if (state.kind == PresenterSubjectKind::SingleTrack) {
                track_id_ = state.track_id;
            }
        }
        if (state.kind != PresenterSubjectKind::SingleTrack) {
            return {};
        }
        if (!std::isfinite(dt) || dt < 0.0) {
            dt = 0.0;
        }
        if (scale_valid_) {
            scale_age_seconds_ += dt;
        }
        PresenterBodyEstimate result;
        const bool body_valid = state.pose_usable && state.pose_anchor.valid && state.pose_anchor.body.derived;
        if (!body_valid) {
            posture_ = PresenterPosture::Unknown;
        } else if (!has_pose_timestamp_ || pose_timestamp_ns_ != state.pose_anchor.timestamp_ns) {
            has_pose_timestamp_ = true;
            pose_timestamp_ns_ = state.pose_anchor.timestamp_ns;
            const auto& body = state.pose_anchor.body;
            const auto classification = classify_presenter_posture(body);
            if (classification.classified) {
                posture_ = classification.posture;
                result.posture_measured = true;
                result.knee_drop = classification.knee_drop;
            }
            double sample = 0.0;
            auto source = PresenterScaleSource::None;
            if (body.facing == PoseFacing::Front && body.shoulders.visible && body.shoulder_width >= 1.0f) {
                sample = static_cast<double>(body.shoulder_width) * presenter_shoulder_to_torso_ratio;
                source = PresenterScaleSource::Shoulders;
            } else if (posture_ == PresenterPosture::Standing && body.shoulders.visible && body.hips.visible &&
                       body.torso_length >= presenter_minimum_torso_px) {
                sample = body.torso_length;
                source = PresenterScaleSource::Torso;
            }
            if (source != PresenterScaleSource::None && std::isfinite(sample)) {
                scale_px_ =
                    scale_valid_
                        ? scale_px_ + (sample - scale_px_) *
                                          (1.0 - std::exp(-scale_age_seconds_ / presenter_scale_time_constant_seconds))
                        : sample;
                scale_valid_ = true;
                scale_age_seconds_ = 0.0;
                scale_source_ = source;
            }
        }
        result.posture = posture_;
        result.scale_valid = scale_valid_;
        result.scale_px = scale_px_;
        result.scale_source = scale_source_;
        result.scale_age_ms = scale_valid_ ? scale_age_seconds_ * 1000.0 : 0.0;
        result.apparent_extent = scale_valid_ ? state.subject_box.height / scale_px_ : 0.0;
        return result;
    }

  private:
    int track_id_ = -1;
    PresenterPosture posture_ = PresenterPosture::Unknown;
    bool scale_valid_ = false;
    double scale_px_ = 0.0;
    double scale_age_seconds_ = 0.0;
    PresenterScaleSource scale_source_ = PresenterScaleSource::None;
    bool has_pose_timestamp_ = false;
    uint64_t pose_timestamp_ns_ = 0;
};

class PresenterMotionEstimator {
  public:
    void reset() {
        previous_box_ = {};
        track_id_ = -1;
        has_previous_ = false;
        motion_ = {};
    }

    PresenterMotion update(const PresenterState& state, double dt) {
        if (!std::isfinite(dt) || dt <= 0.0) {
            return motion_;
        }
        const Rect& box = state.subject_box;
        if (state.kind != PresenterSubjectKind::SingleTrack || !box.valid() || !box.finite() ||
            !std::isfinite(box.center_x()) || !std::isfinite(box.center_y())) {
            reset();
            return motion_;
        }
        if (!has_previous_ || track_id_ != state.track_id) {
            reset();
            previous_box_ = box;
            track_id_ = state.track_id;
            has_previous_ = true;
            return motion_;
        }
        const float vx = static_cast<float>((static_cast<double>(box.center_x()) - previous_box_.center_x()) / dt);
        const float vy = static_cast<float>((static_cast<double>(box.center_y()) - previous_box_.center_y()) / dt);
        const float vw = static_cast<float>((static_cast<double>(box.width) - previous_box_.width) / dt);
        const float vh = static_cast<float>((static_cast<double>(box.height) - previous_box_.height) / dt);
        if (!std::isfinite(vx) || !std::isfinite(vy) || !std::isfinite(vw) || !std::isfinite(vh)) {
            reset();
            return motion_;
        }
        const float amount = static_cast<float>(1.0 - std::exp(-dt / presenter_motion_time_constant_seconds));
        motion_.velocity_x = static_cast<float>(static_cast<double>(motion_.velocity_x) +
                                                (static_cast<double>(vx) - motion_.velocity_x) * amount);
        motion_.velocity_y = static_cast<float>(static_cast<double>(motion_.velocity_y) +
                                                (static_cast<double>(vy) - motion_.velocity_y) * amount);
        motion_.velocity_width = static_cast<float>(static_cast<double>(motion_.velocity_width) +
                                                    (static_cast<double>(vw) - motion_.velocity_width) * amount);
        motion_.velocity_height = static_cast<float>(static_cast<double>(motion_.velocity_height) +
                                                     (static_cast<double>(vh) - motion_.velocity_height) * amount);
        motion_.valid = true;
        previous_box_ = box;
        return motion_;
    }

  private:
    Rect previous_box_;
    int track_id_ = -1;
    bool has_previous_ = false;
    PresenterMotion motion_;
};

inline PresenterState make_presenter_state(const std::vector<PersonTrack>& tracks, TrackingMode tracking_mode,
                                           PoseFramingMode pose_framing_mode, const PoseFramingAnchor* pose_anchor) {
    PresenterState state;
    if (!tracks.empty()) {
        if (tracking_mode == TrackingMode::Group) {
            state.kind = PresenterSubjectKind::Group;
            // Same ordered reduction as union_rects, without a temporary heap-allocated box vector.
            float left = tracks.front().box.left();
            float top = tracks.front().box.top();
            float right = tracks.front().box.right();
            float bottom = tracks.front().box.bottom();
            for (const PersonTrack& track : tracks) {
                left = std::min(left, track.box.left());
                top = std::min(top, track.box.top());
                right = std::max(right, track.box.right());
                bottom = std::max(bottom, track.box.bottom());
            }
            state.subject_box = {left, top, right - left, bottom - top};
        } else {
            state.kind = PresenterSubjectKind::SingleTrack;
            const PersonTrack* presenter = select_presenter_track(tracks);
            state.track_id = presenter->id;
            state.subject_box = presenter->box;
        }
    }
    if (pose_anchor != nullptr) {
        state.pose_anchor = *pose_anchor;
    }
    state.pose_usable = state.has_subject() && tracking_mode == TrackingMode::Presenter &&
                        pose_framing_mode == PoseFramingMode::Auto && pose_anchor != nullptr && pose_anchor->valid;
    return state;
}

} // namespace autoframing
