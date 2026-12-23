#pragma once

#include "geometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <stdexcept>
#include <vector>

namespace autoframing {

enum class PoseKeypointId : size_t {
    Nose = 0,
    LeftEye,
    RightEye,
    LeftEar,
    RightEar,
    LeftShoulder,
    RightShoulder,
    LeftElbow,
    RightElbow,
    LeftWrist,
    RightWrist,
    LeftHip,
    RightHip,
    LeftKnee,
    RightKnee,
    LeftAnkle,
    RightAnkle,
    Count,
};

inline constexpr size_t pose_keypoint_count = static_cast<size_t>(PoseKeypointId::Count);

struct PoseKeypoint {
    float x = 0.0f;
    float y = 0.0f;
    float confidence = 0.0f;
    bool valid = false;
};

enum class PoseAnchorMethod { FaceAndShoulders, FaceOnly, ShouldersEstimatedHead, PoseBoxFallback, TrackBoxFallback };

struct PersonPose {
    Rect source_space_person_box;
    float person_confidence = 0.0f;
    std::array<PoseKeypoint, pose_keypoint_count> keypoints{};
    uint64_t timestamp_ns = 0;
    size_t valid_keypoint_count = 0;
    size_t face_keypoint_count = 0;
    size_t shoulder_keypoint_count = 0;
};

struct PoseResult {
    std::vector<PersonPose> people;
    uint64_t timestamp_ns = 0;
    bool supported = false;
    std::string error;
};

enum class PoseFacing { Unknown, Front, Left, Right, Away };

// Diagnostic heuristics only: visibility and facing thresholds are not calibrated.
inline constexpr float pose_facing_front_offset = 0.20f;

struct PoseBodyRegion {
    float x = 0.0f;
    float y = 0.0f;
    float confidence = 0.0f;
    uint32_t valid_keypoint_count = 0;
    bool visible = false;
};

struct PoseBodyObservation {
    PoseBodyRegion head;
    PoseBodyRegion shoulders;
    PoseBodyRegion hips;
    PoseBodyRegion knees;
    PoseBodyRegion ankles;
    float person_confidence = 0.0f;
    float shoulder_width = 0.0f;
    float hip_width = 0.0f;
    float torso_length = 0.0f;
    PoseFacing facing = PoseFacing::Unknown;
    float facing_offset = 0.0f;
    bool derived = false;
};

struct PoseFramingAnchor {
    float anchor_x = 0.0f;
    float anchor_y = 0.0f;
    float head_center_x = 0.0f;
    float head_center_y = 0.0f;
    float shoulder_center_x = 0.0f;
    float shoulder_center_y = 0.0f;
    float shoulder_width = 0.0f;
    float estimated_head_top = 0.0f;
    Rect estimated_upper_body_bounds;
    float confidence = 0.0f;
    PoseAnchorMethod method = PoseAnchorMethod::TrackBoxFallback;
    uint64_t timestamp_ns = 0;
    bool valid = false;
    PoseBodyObservation body;
};

struct PoseDiagnostics {
    size_t instances_found = 0;
    int selected_instance = -1;
    float association_iou = 0.0f;
    float association_center_distance = 0.0f;
    std::string rejected_reason;
};

struct PoseAssociation {
    int index = -1;
    float iou = 0.0f;
    float center_distance = 0.0f;
    float score = 0.0f;
    std::string rejection;
    bool matched() const { return index >= 0; }
};

inline const char* pose_anchor_method_to_string(PoseAnchorMethod method) {
    switch (method) {
    case PoseAnchorMethod::FaceAndShoulders:
        return "face and shoulders";
    case PoseAnchorMethod::FaceOnly:
        return "face only";
    case PoseAnchorMethod::ShouldersEstimatedHead:
        return "shoulders estimated head";
    case PoseAnchorMethod::PoseBoxFallback:
        return "pose box fallback";
    case PoseAnchorMethod::TrackBoxFallback:
    default:
        return "track box fallback";
    }
}

inline bool valid_pose_keypoint(const PoseKeypoint& point, float threshold) {
    return point.valid && std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.confidence) &&
           point.confidence >= threshold;
}

inline PoseBodyObservation derive_pose_body_observation(const PersonPose& pose, float threshold = .30f) {
    PoseBodyObservation body;
    body.derived = true;
    body.person_confidence = std::isfinite(pose.person_confidence) ? pose.person_confidence : 0.0f;
    const auto key = [&pose](PoseKeypointId id) -> const PoseKeypoint& {
        return pose.keypoints[static_cast<size_t>(id)];
    };
    const auto valid = [&](PoseKeypointId id) { return valid_pose_keypoint(key(id), threshold); };
    const auto region = [&](std::initializer_list<PoseKeypointId> ids) {
        PoseBodyRegion result;
        double x = 0.0, y = 0.0, confidence = 0.0;
        for (const auto id : ids) {
            if (valid(id)) {
                x += key(id).x;
                y += key(id).y;
                confidence += key(id).confidence;
                ++result.valid_keypoint_count;
            }
        }
        if (result.valid_keypoint_count != 0) {
            result.x = static_cast<float>(x / result.valid_keypoint_count);
            result.y = static_cast<float>(y / result.valid_keypoint_count);
            result.confidence = static_cast<float>(confidence / result.valid_keypoint_count);
        }
        return result;
    };
    const auto distance = [](float ax, float ay, float bx, float by) {
        const float result = static_cast<float>(std::hypot(static_cast<double>(ax) - bx, static_cast<double>(ay) - by));
        return std::isfinite(result) ? result : 0.0f;
    };
    body.head = region({PoseKeypointId::Nose, PoseKeypointId::LeftEye, PoseKeypointId::RightEye,
                        PoseKeypointId::LeftEar, PoseKeypointId::RightEar});
    body.shoulders = region({PoseKeypointId::LeftShoulder, PoseKeypointId::RightShoulder});
    body.hips = region({PoseKeypointId::LeftHip, PoseKeypointId::RightHip});
    body.knees = region({PoseKeypointId::LeftKnee, PoseKeypointId::RightKnee});
    body.ankles = region({PoseKeypointId::LeftAnkle, PoseKeypointId::RightAnkle});
    body.head.visible =
        valid(PoseKeypointId::Nose) || (valid(PoseKeypointId::LeftEye) && valid(PoseKeypointId::RightEye));
    body.shoulders.visible = body.shoulders.valid_keypoint_count == 2;
    body.hips.visible = body.hips.valid_keypoint_count == 2;
    body.knees.visible = body.knees.valid_keypoint_count >= 1;
    body.ankles.visible = body.ankles.valid_keypoint_count >= 1;
    if (body.shoulders.visible) {
        body.shoulder_width = distance(key(PoseKeypointId::LeftShoulder).x, key(PoseKeypointId::LeftShoulder).y,
                                       key(PoseKeypointId::RightShoulder).x, key(PoseKeypointId::RightShoulder).y);
    }
    if (body.hips.visible) {
        body.hip_width = distance(key(PoseKeypointId::LeftHip).x, key(PoseKeypointId::LeftHip).y,
                                  key(PoseKeypointId::RightHip).x, key(PoseKeypointId::RightHip).y);
    }
    if (body.shoulders.visible && body.hips.visible) {
        body.torso_length = distance(body.shoulders.x, body.shoulders.y, body.hips.x, body.hips.y);
    }
    if (valid(PoseKeypointId::Nose) && body.shoulders.visible && body.shoulder_width >= 1.0f) {
        body.facing_offset = static_cast<float>((static_cast<double>(key(PoseKeypointId::Nose).x) - body.shoulders.x) /
                                                body.shoulder_width);
        if (std::isfinite(body.facing_offset)) {
            body.facing = std::fabs(body.facing_offset) <= pose_facing_front_offset ? PoseFacing::Front
                          : body.facing_offset < 0.0f                               ? PoseFacing::Left
                                                                                    : PoseFacing::Right;
        } else {
            body.facing_offset = 0.0f;
        }
    }
    // Measured on recorded test clips; this record-only rule is not calibrated elsewhere.
    if (body.shoulders.visible && !body.head.visible) {
        body.facing = PoseFacing::Away;
        body.facing_offset = 0.0f;
    }
    return body;
}

inline PoseAssociation associate_pose_to_track(const std::vector<PersonPose>& poses, const Rect& track_box) {
    PoseAssociation best;
    if (!track_box.valid()) {
        best.rejection = "selected track has no valid box";
        return best;
    }
    const float diagonal = std::sqrt(track_box.width * track_box.width + track_box.height * track_box.height);
    for (size_t i = 0; i < poses.size(); ++i) {
        const Rect& box = poses[i].source_space_person_box;
        if (!box.valid())
            continue;
        const float iou = intersection_over_union(box, track_box);
        const float dx = box.center_x() - track_box.center_x();
        const float dy = box.center_y() - track_box.center_y();
        const float distance = std::sqrt(dx * dx + dy * dy);
        const bool contained = box.center_x() >= track_box.left() - track_box.width * .25f &&
                               box.center_x() <= track_box.right() + track_box.width * .25f &&
                               box.center_y() >= track_box.top() - track_box.height * .25f &&
                               box.center_y() <= track_box.bottom() + track_box.height * .25f;
        if ((iou < .05f && distance > diagonal * .60f) || !contained)
            continue;
        const float score = iou * .70f + (1.0f - std::min(1.0f, distance / std::max(1.0f, diagonal))) * .25f +
                            std::clamp(poses[i].person_confidence, 0.0f, 1.0f) * .05f;
        if (!best.matched() || score > best.score)
            best = {static_cast<int>(i), iou, distance, score, {}};
    }
    if (!best.matched())
        best.rejection = "no pose sufficiently overlaps the selected track";
    return best;
}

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
    anchor.body = derive_pose_body_observation(pose, threshold);
    return anchor;
}

} // namespace autoframing
