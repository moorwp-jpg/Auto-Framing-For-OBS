#pragma once

#include "pose.hpp"

namespace autoframing::reference {

inline PoseFramingAnchor derive_pose_framing_anchor(const PersonPose& pose, const Rect& track_box,
                                                    float threshold = .30f) {
    PoseFramingAnchor anchor;
    anchor.timestamp_ns = pose.timestamp_ns;
    const auto key = [&pose](PoseKeypointId id) -> const PoseKeypoint& {
        return pose.keypoints[static_cast<size_t>(id)];
    };
    const PoseKeypoint& nose = key(PoseKeypointId::Nose);
    const PoseKeypoint& left_eye = key(PoseKeypointId::LeftEye);
    const PoseKeypoint& right_eye = key(PoseKeypointId::RightEye);
    const PoseKeypoint& left_shoulder = key(PoseKeypointId::LeftShoulder);
    const PoseKeypoint& right_shoulder = key(PoseKeypointId::RightShoulder);
    const bool has_nose = valid_pose_keypoint(nose, threshold);
    const bool has_left_eye = valid_pose_keypoint(left_eye, threshold);
    const bool has_right_eye = valid_pose_keypoint(right_eye, threshold);
    const bool has_face = has_nose || (has_left_eye && has_right_eye);
    const bool has_shoulders =
        valid_pose_keypoint(left_shoulder, threshold) && valid_pose_keypoint(right_shoulder, threshold);
    if (has_face) {
        float sum_x = 0.0f, sum_y = 0.0f, sum_weight = 0.0f;
        const auto add = [&](const PoseKeypoint& point, float weight) {
            if (valid_pose_keypoint(point, threshold)) {
                sum_x += point.x * weight;
                sum_y += point.y * weight;
                sum_weight += weight;
            }
        };
        add(nose, 1.5f);
        add(left_eye, 1.0f);
        add(right_eye, 1.0f);
        anchor.head_center_x = sum_x / sum_weight;
        anchor.head_center_y = sum_y / sum_weight;
        anchor.confidence = std::min(1.0f, (sum_weight / 3.5f) * pose.person_confidence);
        float face_scale = has_left_eye && has_right_eye ? std::fabs(left_eye.x - right_eye.x) : 0.0f;
        if (has_shoulders) {
            anchor.shoulder_center_x = (left_shoulder.x + right_shoulder.x) * .5f;
            anchor.shoulder_center_y = (left_shoulder.y + right_shoulder.y) * .5f;
            anchor.shoulder_width = std::hypot(left_shoulder.x - right_shoulder.x, left_shoulder.y - right_shoulder.y);
            if (track_box.valid() &&
                (anchor.shoulder_width < track_box.width * .08f || anchor.shoulder_width > track_box.width * 1.60f))
                return {};
            const float head_height = std::max(face_scale * 1.4f, anchor.shoulder_width * .27f);
            anchor.estimated_head_top = std::max(track_box.valid() ? track_box.top() - track_box.height * .12f : 0.0f,
                                                 anchor.head_center_y - head_height);
            anchor.anchor_x = anchor.head_center_x * .65f + anchor.shoulder_center_x * .35f;
            anchor.anchor_y = anchor.head_center_y + (anchor.shoulder_center_y - anchor.head_center_y) * .25f;
            anchor.method = PoseAnchorMethod::FaceAndShoulders;
        } else {
            const float head_height = std::max(face_scale * 1.4f, track_box.valid() ? track_box.height * .10f : 12.0f);
            anchor.estimated_head_top = std::max(track_box.valid() ? track_box.top() - track_box.height * .12f : 0.0f,
                                                 anchor.head_center_y - head_height);
            anchor.anchor_x = anchor.head_center_x;
            anchor.anchor_y = anchor.head_center_y;
            anchor.method = PoseAnchorMethod::FaceOnly;
        }
    } else if (has_shoulders) {
        anchor.shoulder_center_x = (left_shoulder.x + right_shoulder.x) * .5f;
        anchor.shoulder_center_y = (left_shoulder.y + right_shoulder.y) * .5f;
        anchor.shoulder_width = std::hypot(left_shoulder.x - right_shoulder.x, left_shoulder.y - right_shoulder.y);
        if (track_box.valid() &&
            (anchor.shoulder_width < track_box.width * .08f || anchor.shoulder_width > track_box.width * 1.60f))
            return {};
        const float head_offset =
            std::max(anchor.shoulder_width * .48f, track_box.valid() ? track_box.height * .15f : 1.0f);
        anchor.head_center_x = anchor.shoulder_center_x;
        anchor.head_center_y = anchor.shoulder_center_y - head_offset;
        anchor.estimated_head_top = anchor.head_center_y - head_offset * .60f;
        anchor.anchor_x = anchor.head_center_x;
        anchor.anchor_y = anchor.head_center_y + head_offset * .35f;
        anchor.confidence = std::min(1.0f, pose.person_confidence * .70f);
        anchor.method = PoseAnchorMethod::ShouldersEstimatedHead;
    } else if (pose.source_space_person_box.valid()) {
        anchor.anchor_x = pose.source_space_person_box.center_x();
        anchor.anchor_y = pose.source_space_person_box.center_y();
        anchor.head_center_x = anchor.anchor_x;
        anchor.head_center_y = pose.source_space_person_box.top() + pose.source_space_person_box.height * .18f;
        anchor.estimated_head_top = pose.source_space_person_box.top();
        anchor.confidence = pose.person_confidence * .5f;
        anchor.method = PoseAnchorMethod::PoseBoxFallback;
    } else if (track_box.valid()) {
        anchor.anchor_x = track_box.center_x();
        anchor.anchor_y = track_box.center_y();
        anchor.head_center_x = anchor.anchor_x;
        anchor.head_center_y = track_box.top() + track_box.height * .18f;
        anchor.estimated_head_top = track_box.top();
        anchor.method = PoseAnchorMethod::TrackBoxFallback;
    }
    if (track_box.valid()) {
        anchor.estimated_head_top =
            std::clamp(anchor.estimated_head_top, track_box.top() - track_box.height * .20f, track_box.bottom());
        const float upper_left =
            std::min(anchor.head_center_x - std::max(anchor.shoulder_width, track_box.width * .35f), track_box.left());
        const float upper_right =
            std::max(anchor.head_center_x + std::max(anchor.shoulder_width, track_box.width * .35f), track_box.right());
        anchor.estimated_upper_body_bounds = {
            upper_left, anchor.estimated_head_top, upper_right - upper_left,
            std::max(track_box.height * .55f, track_box.bottom() - anchor.estimated_head_top)};
    }
    anchor.valid = std::isfinite(anchor.anchor_x) && std::isfinite(anchor.anchor_y) &&
                   std::isfinite(anchor.estimated_head_top) && anchor.confidence > 0.0f;
    return anchor;
}

} // namespace autoframing::reference
