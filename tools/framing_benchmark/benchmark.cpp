#include "presenter_state.hpp"
#include "benchmark.hpp"

#include "tracker/bytetrack_tracker.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace autoframing::benchmark {
namespace {

constexpr const char* ground_truth_header =
    "timestamp_ms,person_id,is_target,visible,x,y,width,height,head_x,head_y,reference_crop_x,reference_crop_y,"
    "reference_crop_width,reference_crop_height";
constexpr const char* detection_header =
    "timestamp_ms,detection_index,x,y,width,height,confidence,class_id,inference_ms";

std::vector<std::string> split_csv(const std::string& line) {
    std::vector<std::string> fields;
    std::string field;
    std::istringstream stream(line);
    while (std::getline(stream, field, ',')) {
        fields.push_back(field);
    }
    if (!line.empty() && line.back() == ',') {
        fields.emplace_back();
    }
    return fields;
}

int64_t parse_i64(const std::string& value, const char* name) {
    if (value.empty()) {
        throw std::runtime_error(std::string(name) + " is empty");
    }
    size_t used = 0;
    const int64_t parsed = std::stoll(value, &used);
    if (used != value.size()) {
        throw std::runtime_error(std::string(name) + " is not an integer: " + value);
    }
    return parsed;
}

float parse_float(const std::string& value, const char* name) {
    if (value.empty()) {
        throw std::runtime_error(std::string(name) + " is empty");
    }
    size_t used = 0;
    const float parsed = std::stof(value, &used);
    if (used != value.size() || !std::isfinite(parsed)) {
        throw std::runtime_error(std::string(name) + " is not finite: " + value);
    }
    return parsed;
}

double parse_double(const std::string& value, const char* name) {
    if (value.empty()) {
        throw std::runtime_error(std::string(name) + " is empty");
    }
    size_t used = 0;
    const double parsed = std::stod(value, &used);
    if (used != value.size() || !std::isfinite(parsed)) {
        throw std::runtime_error(std::string(name) + " is not finite: " + value);
    }
    return parsed;
}

bool parse_bool(const std::string& value, const char* name) {
    if (value == "true")
        return true;
    if (value == "false")
        return false;
    throw std::runtime_error(std::string(name) + " must be true or false: " + value);
}

bool in_ranges(int64_t timestamp_ms, const std::vector<TimeRange>& ranges) {
    return std::any_of(ranges.begin(), ranges.end(), [timestamp_ms](const TimeRange& range) {
        return timestamp_ms >= range.start_ms && timestamp_ms <= range.end_ms;
    });
}

Rect lerp_rect(const Rect& a, const Rect& b, float amount) {
    return {a.x + (b.x - a.x) * amount, a.y + (b.y - a.y) * amount, a.width + (b.width - a.width) * amount,
            a.height + (b.height - a.height) * amount};
}

GroundTruthSample interpolate_truth(const GroundTruthSample& a, const GroundTruthSample& b, int64_t timestamp_ms) {
    GroundTruthSample result = a;
    result.timestamp_ms = timestamp_ms;
    if (!a.visible || !b.visible || b.timestamp_ms <= a.timestamp_ms) {
        return result;
    }
    const float amount =
        static_cast<float>(timestamp_ms - a.timestamp_ms) / static_cast<float>(b.timestamp_ms - a.timestamp_ms);
    result.box = lerp_rect(a.box, b.box, amount);
    if (a.head_x && a.head_y && b.head_x && b.head_y) {
        result.head_x = *a.head_x + (*b.head_x - *a.head_x) * amount;
        result.head_y = *a.head_y + (*b.head_y - *a.head_y) * amount;
    } else {
        result.head_x.reset();
        result.head_y.reset();
    }
    if (a.reference_crop && b.reference_crop) {
        result.reference_crop = lerp_rect(*a.reference_crop, *b.reference_crop, amount);
    } else {
        result.reference_crop.reset();
    }
    return result;
}

std::optional<GroundTruthSample> truth_for_person_at(const std::vector<GroundTruthSample>& truth,
                                                     const std::string& person_id, int64_t timestamp_ms) {
    const GroundTruthSample* previous = nullptr;
    const GroundTruthSample* next = nullptr;
    for (const auto& sample : truth) {
        if (sample.person_id != person_id)
            continue;
        if (sample.timestamp_ms == timestamp_ms)
            return sample;
        if (sample.timestamp_ms < timestamp_ms) {
            if (previous == nullptr || sample.timestamp_ms > previous->timestamp_ms)
                previous = &sample;
        } else if (next == nullptr || sample.timestamp_ms < next->timestamp_ms) {
            next = &sample;
        }
    }
    if (previous == nullptr)
        return std::nullopt;
    if (next != nullptr && previous->visible && next->visible) {
        return interpolate_truth(*previous, *next, timestamp_ms);
    }
    GroundTruthSample result = *previous;
    result.timestamp_ms = timestamp_ms;
    return result;
}

std::vector<GroundTruthSample> visible_truth_at(const std::vector<GroundTruthSample>& truth, int64_t timestamp_ms) {
    std::vector<std::string> ids;
    for (const auto& sample : truth) {
        if (std::find(ids.begin(), ids.end(), sample.person_id) == ids.end())
            ids.push_back(sample.person_id);
    }
    std::vector<GroundTruthSample> result;
    for (const auto& id : ids) {
        auto sample = truth_for_person_at(truth, id, timestamp_ms);
        if (sample && sample->visible && sample->box.valid())
            result.push_back(*sample);
    }
    return result;
}

float center_distance_normalized(const Rect& a, const Rect& b, const Size& source) {
    const float dx = a.center_x() - b.center_x();
    const float dy = a.center_y() - b.center_y();
    const float diagonal = std::sqrt(source.width * source.width + source.height * source.height);
    return diagonal > 0.0f ? std::sqrt(dx * dx + dy * dy) / diagonal : std::numeric_limits<float>::infinity();
}

AssociationResult associate(const Rect& selected, const std::vector<GroundTruthSample>& people, const Size& source,
                            const Thresholds& thresholds) {
    struct Candidate {
        std::string id;
        float score;
    };
    std::vector<Candidate> candidates;
    for (const auto& person : people) {
        const float iou = intersection_over_union(selected, person.box);
        float score = 0.0f;
        if (iou >= thresholds.association_iou) {
            score = iou;
        } else {
            const float distance = center_distance_normalized(selected, person.box, source);
            if (distance <= thresholds.center_distance_normalized) {
                score = thresholds.association_iou *
                        (1.0f - distance / std::max(0.0001f, thresholds.center_distance_normalized));
            }
        }
        if (score > 0.0f)
            candidates.push_back({person.person_id, score});
    }
    if (candidates.empty())
        return {};
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.score != b.score)
            return a.score > b.score;
        return a.id < b.id;
    });
    AssociationResult result;
    result.person_id = candidates.front().id;
    result.score = candidates.front().score;
    result.matched = true;
    result.ambiguous =
        candidates.size() > 1 && std::fabs(candidates[0].score - candidates[1].score) < thresholds.ambiguity_delta;
    return result;
}

const PersonTrack* choose_presenter_track(const std::vector<PersonTrack>& tracks) {
    return select_presenter_track(tracks);
}

const PersonTrack* choose_target_track_for_lock(const std::vector<PersonTrack>& tracks,
                                                const std::vector<GroundTruthSample>& ground_truth,
                                                int64_t timestamp_ms, const EvaluationConfig& config) {
    const auto people = visible_truth_at(ground_truth, timestamp_ms);
    const PersonTrack* best = nullptr;
    float best_score = -1.0f;
    for (const auto& track : tracks) {
        const auto association = associate(track.box, people, config.source_size, config.thresholds);
        if (association.matched && !association.ambiguous && association.person_id == config.intended_presenter_id &&
            association.score > best_score) {
            best = &track;
            best_score = association.score;
        }
    }
    return best;
}

std::vector<PersonTrack> filter_locked(const std::vector<PersonTrack>& tracks, int locked_track_id) {
    if (locked_track_id < 0)
        return tracks;
    std::vector<PersonTrack> result;
    for (const auto& track : tracks) {
        if (track.id == locked_track_id)
            result.push_back(track);
    }
    return result;
}

TrackerUpdateOptions tracker_options(bool lock_active, int locked_track_id) {
    TrackerUpdateOptions options;
    if (lock_active && locked_track_id >= 0) {
        options.allow_new_tracks = false;
        options.locked_track_ids = {locked_track_id};
    }
    return options;
}

double percentile(std::vector<double> values, double p) {
    if (values.empty())
        return 0.0;
    std::sort(values.begin(), values.end());
    const double position = std::clamp(p, 0.0, 1.0) * static_cast<double>(values.size() - 1);
    const size_t lower = static_cast<size_t>(std::floor(position));
    const size_t upper = static_cast<size_t>(std::ceil(position));
    if (lower == upper)
        return values[lower];
    const double amount = position - static_cast<double>(lower);
    return values[lower] + (values[upper] - values[lower]) * amount;
}

double mean(const std::vector<double>& values) {
    return values.empty() ? 0.0 : std::accumulate(values.begin(), values.end(), 0.0) / values.size();
}

float containment(const Rect& outer, const Rect& inner) {
    if (!outer.valid() || !inner.valid())
        return 0.0f;
    const float left = std::max(outer.left(), inner.left());
    const float top = std::max(outer.top(), inner.top());
    const float right = std::min(outer.right(), inner.right());
    const float bottom = std::min(outer.bottom(), inner.bottom());
    const float area = std::max(0.0f, right - left) * std::max(0.0f, bottom - top);
    return inner.area() > 0.0f ? area / inner.area() : 0.0f;
}

EvaluationMetrics compute_metrics(const EvaluationConfig& config, const std::vector<EvaluatedFrame>& frames) {
    EvaluationMetrics metrics;
    std::vector<double> reacquisition_latencies;
    std::vector<double> horizontal_errors;
    std::vector<double> headroom_errors;
    std::vector<double> size_errors;
    std::vector<double> velocities;
    std::vector<double> accelerations;
    std::vector<double> jerks;
    std::vector<double> target_jumps;
    std::vector<double> current_jumps;
    uint64_t partial_outside_samples = 0;
    uint64_t head_risk_samples = 0;
    uint64_t head_samples = 0;

    const double diagonal = std::sqrt(config.source_size.width * config.source_size.width +
                                      config.source_size.height * config.source_size.height);

    bool loss_active = false;
    int64_t loss_start = -1;
    bool switch_active = false;
    int64_t switch_start = -1;
    bool target_was_visible = false;
    bool target_seen_before = false;
    int64_t return_timestamp = -1;
    bool reacquisition_resolved = true;
    int64_t target_candidate_start = -1;
    int64_t wrong_candidate_start = -1;

    double previous_dx = 0.0;
    double previous_zoom_delta = 0.0;
    bool have_direction = false;
    bool have_zoom_direction = false;
    double previous_speed = 0.0;
    double previous_acceleration = 0.0;
    bool have_speed = false;
    bool have_acceleration = false;

    for (size_t i = 0; i < frames.size(); ++i) {
        const auto& frame = frames[i];
        const bool excluded = in_ranges(frame.timestamp_ms, config.excluded_ranges);
        if (!excluded && !frame.ambiguous)
            ++metrics.evaluable_samples;
        if (!excluded && frame.ambiguous)
            ++metrics.ambiguous_samples;

        if (!excluded && frame.target_visible && !frame.ambiguous) {
            ++metrics.target_visible_samples;
            if (frame.target_associated)
                ++metrics.target_associated_samples;

            if (!frame.target_associated && !frame.wrong_subject) {
                if (loss_start < 0)
                    loss_start = frame.timestamp_ms;
                if (!loss_active && frame.timestamp_ms - loss_start >= config.thresholds.loss_debounce_ms) {
                    ++metrics.track_loss_count;
                    loss_active = true;
                }
            } else {
                loss_start = -1;
                loss_active = false;
            }

            if (frame.wrong_subject) {
                if (switch_start < 0)
                    switch_start = frame.timestamp_ms;
                if (!switch_active && frame.timestamp_ms - switch_start >= config.thresholds.switch_debounce_ms) {
                    ++metrics.unwanted_subject_switch_count;
                    switch_active = true;
                }
            } else {
                switch_start = -1;
                switch_active = false;
            }
        } else if (!frame.target_visible) {
            loss_start = -1;
            loss_active = false;
            switch_start = -1;
            switch_active = false;
        }

        if (frame.target_visible && !target_was_visible && target_seen_before) {
            return_timestamp = frame.timestamp_ms;
            reacquisition_resolved = false;
            target_candidate_start = -1;
            wrong_candidate_start = -1;
        }
        if (!reacquisition_resolved && frame.target_visible && !frame.ambiguous) {
            if (frame.target_associated) {
                if (target_candidate_start < 0)
                    target_candidate_start = frame.timestamp_ms;
                wrong_candidate_start = -1;
                if (frame.timestamp_ms - target_candidate_start >= config.thresholds.reacquisition_debounce_ms) {
                    ++metrics.successful_reacquisition_count;
                    reacquisition_latencies.push_back(static_cast<double>(target_candidate_start - return_timestamp));
                    reacquisition_resolved = true;
                }
            } else if (frame.wrong_subject) {
                if (wrong_candidate_start < 0)
                    wrong_candidate_start = frame.timestamp_ms;
                target_candidate_start = -1;
                if (frame.timestamp_ms - wrong_candidate_start >= config.thresholds.reacquisition_debounce_ms) {
                    ++metrics.incorrect_reacquisition_count;
                    reacquisition_resolved = true;
                }
            } else {
                target_candidate_start = -1;
                wrong_candidate_start = -1;
            }
        }
        if (frame.target_visible)
            target_seen_before = true;
        target_was_visible = frame.target_visible;

        if (!excluded && !frame.ambiguous && frame.target_visible && frame.target_truth && frame.crop.valid()) {
            const auto& truth = *frame.target_truth;
            const double actual_x = (truth.box.center_x() - frame.crop.x) / frame.crop.width;
            double desired_x = 0.5;
            if (truth.reference_crop && truth.reference_crop->valid())
                desired_x = (truth.box.center_x() - truth.reference_crop->x) / truth.reference_crop->width;
            horizontal_errors.push_back(std::fabs(actual_x - desired_x));

            if (containment(frame.crop, truth.box) < config.thresholds.containment_threshold)
                ++partial_outside_samples;

            if (truth.head_x && truth.head_y) {
                ++head_samples;
                const double hx = (*truth.head_x - frame.crop.x) / frame.crop.width;
                const double hy = (*truth.head_y - frame.crop.y) / frame.crop.height;
                const double margin = config.thresholds.head_boundary_margin_normalized;
                if (hx < margin || hx > 1.0 - margin || hy < margin || hy > 1.0 - margin)
                    ++head_risk_samples;
                if (truth.reference_crop && truth.reference_crop->valid()) {
                    const double desired_head_y =
                        (*truth.head_y - truth.reference_crop->y) / truth.reference_crop->height;
                    headroom_errors.push_back(std::fabs(hy - desired_head_y));
                }
            }

            if (truth.reference_crop && truth.reference_crop->valid()) {
                const double desired_scale = truth.box.width / truth.reference_crop->width;
                const double actual_scale = truth.box.width / frame.crop.width;
                size_errors.push_back(std::fabs(actual_scale - desired_scale));
            }
        }

        if (i == 0 || !frames[i - 1].crop.valid() || !frame.crop.valid())
            continue;
        const auto& previous = frames[i - 1];
        const double dt = static_cast<double>(frame.timestamp_ms - previous.timestamp_ms) / 1000.0;
        if (dt <= 0.0 || diagonal <= 0.0)
            continue;

        const double dx = (frame.crop.center_x() - previous.crop.center_x()) / diagonal;
        const double dy = (frame.crop.center_y() - previous.crop.center_y()) / diagonal;
        const double travel = std::sqrt(dx * dx + dy * dy);
        metrics.total_crop_travel_normalized += travel;
        const bool stationary = in_ranges(frame.timestamp_ms, config.stationary_ranges);
        if (stationary)
            metrics.stationary_crop_travel_normalized += travel;

        const double signed_dx = dx;
        const double deadband = config.thresholds.direction_noise_deadband_normalized;
        if (std::fabs(signed_dx) >= deadband) {
            if (have_direction && signed_dx * previous_dx < 0.0) {
                ++metrics.direction_reversal_count;
                if (stationary)
                    ++metrics.stationary_direction_reversal_count;
            }
            previous_dx = signed_dx;
            have_direction = true;
        }

        const double zoom_delta = (frame.crop.width - previous.crop.width) / config.source_size.width;
        if (std::fabs(zoom_delta) >= deadband) {
            if (have_zoom_direction && zoom_delta * previous_zoom_delta < 0.0)
                ++metrics.zoom_oscillation_count;
            previous_zoom_delta = zoom_delta;
            have_zoom_direction = true;
        }

        const double speed = travel / dt;
        velocities.push_back(speed);
        if (have_speed) {
            const double acceleration = std::fabs(speed - previous_speed) / dt;
            accelerations.push_back(acceleration);
            if (have_acceleration)
                jerks.push_back(std::fabs(acceleration - previous_acceleration) / dt);
            previous_acceleration = acceleration;
            have_acceleration = true;
        }
        previous_speed = speed;
        have_speed = true;

        target_jumps.push_back(crop_delta_pixels(previous.target_crop, frame.target_crop) / diagonal);
        current_jumps.push_back(crop_delta_pixels(previous.crop, frame.crop) / diagonal);
    }

    metrics.target_coverage = metrics.target_visible_samples == 0
                                  ? 0.0
                                  : static_cast<double>(metrics.target_associated_samples) /
                                        static_cast<double>(metrics.target_visible_samples);
    metrics.reacquisition_latency_mean_ms = mean(reacquisition_latencies);
    metrics.reacquisition_latency_p50_ms = percentile(reacquisition_latencies, 0.50);
    metrics.reacquisition_latency_p95_ms = percentile(reacquisition_latencies, 0.95);
    metrics.horizontal_target_error_mean = mean(horizontal_errors);
    metrics.horizontal_target_error_p95 = percentile(horizontal_errors, 0.95);
    metrics.headroom_error_mean = mean(headroom_errors);
    metrics.headroom_error_p95 = percentile(headroom_errors, 0.95);
    metrics.subject_size_error_mean = mean(size_errors);
    metrics.partial_outside_fraction =
        metrics.target_visible_samples == 0
            ? 0.0
            : static_cast<double>(partial_outside_samples) / static_cast<double>(metrics.target_visible_samples);
    metrics.head_boundary_risk_fraction =
        head_samples == 0 ? 0.0 : static_cast<double>(head_risk_samples) / head_samples;
    metrics.center_velocity_p95 = percentile(velocities, 0.95);
    metrics.center_acceleration_p95 = percentile(accelerations, 0.95);
    metrics.center_jerk_p95 = percentile(jerks, 0.95);
    metrics.target_crop_jump_p95_normalized = percentile(target_jumps, 0.95);
    metrics.target_crop_jump_max_normalized =
        target_jumps.empty() ? 0.0 : *std::max_element(target_jumps.begin(), target_jumps.end());
    metrics.current_crop_jump_p95_normalized = percentile(current_jumps, 0.95);
    metrics.current_crop_jump_max_normalized =
        current_jumps.empty() ? 0.0 : *std::max_element(current_jumps.begin(), current_jumps.end());
    return metrics;
}

void copy_preset(AutoFramingSettings& settings, const UserPresetDefinition& preset) {
    settings.auto_framing_enabled = preset.auto_framing_enabled;
    settings.model_family = preset.model_family;
    settings.detector_model_quality = preset.detector_model_quality;
    settings.tracking_algorithm = preset.tracking_algorithm;
    settings.tracking_mode = preset.tracking_mode;
    settings.framing_preset = preset.framing_preset;
    settings.tracking_sensitivity = preset.tracking_sensitivity;
    settings.tracking_speed = preset.tracking_speed;
    settings.min_zoom = preset.min_zoom;
    settings.max_zoom = preset.max_zoom;
    settings.detection_interval_ms = preset.detection_interval_ms;
    settings.detector_score_floor = preset.detector_score_floor;
    settings.detection_confidence = preset.detection_confidence;
    settings.pose_framing_mode = preset.pose_framing_mode;
    settings.pose_model_quality = preset.pose_model_quality;
    settings.pose_interval_ms = preset.pose_interval_ms;
}

void write_rect(std::ostream& out, const Rect& rect) {
    out << rect.x << ',' << rect.y << ',' << rect.width << ',' << rect.height;
}

} // namespace

std::vector<GroundTruthSample> read_ground_truth_csv(const std::string& path) {
    std::ifstream input(path);
    if (!input)
        throw std::runtime_error("Unable to open ground-truth CSV: " + path);
    std::string line;
    if (!std::getline(input, line) || line != ground_truth_header)
        throw std::runtime_error("Unexpected ground-truth CSV header: " + path);
    std::vector<GroundTruthSample> result;
    while (std::getline(input, line)) {
        if (line.empty())
            continue;
        const auto fields = split_csv(line);
        if (fields.size() != 14)
            throw std::runtime_error("Ground-truth row does not contain 14 fields: " + line);
        GroundTruthSample row;
        row.timestamp_ms = parse_i64(fields[0], "timestamp_ms");
        row.person_id = fields[1];
        row.is_target = parse_bool(fields[2], "is_target");
        row.visible = parse_bool(fields[3], "visible");
        if (!fields[4].empty())
            row.box = {parse_float(fields[4], "x"), parse_float(fields[5], "y"), parse_float(fields[6], "width"),
                       parse_float(fields[7], "height")};
        if (!fields[8].empty() && !fields[9].empty()) {
            row.head_x = parse_float(fields[8], "head_x");
            row.head_y = parse_float(fields[9], "head_y");
        }
        if (!fields[10].empty()) {
            row.reference_crop =
                Rect{parse_float(fields[10], "reference_crop_x"), parse_float(fields[11], "reference_crop_y"),
                     parse_float(fields[12], "reference_crop_width"), parse_float(fields[13], "reference_crop_height")};
        }
        result.push_back(std::move(row));
    }
    return result;
}

std::vector<DetectionFrame> read_detection_csv(const std::string& path) {
    std::ifstream input(path);
    if (!input)
        throw std::runtime_error("Unable to open detection CSV: " + path);
    std::string line;
    if (!std::getline(input, line) || line != detection_header)
        throw std::runtime_error("Unexpected detection CSV header: " + path);
    std::map<int64_t, DetectionFrame> grouped;
    while (std::getline(input, line)) {
        if (line.empty())
            continue;
        const auto fields = split_csv(line);
        if (fields.size() != 9)
            throw std::runtime_error("Detection row does not contain 9 fields: " + line);
        const int64_t timestamp_ms = parse_i64(fields[0], "timestamp_ms");
        auto& frame = grouped[timestamp_ms];
        frame.timestamp_ms = timestamp_ms;
        if (!fields[8].empty())
            frame.inference_ms = parse_double(fields[8], "inference_ms");
        if (fields[1].empty())
            continue;
        Detection detection;
        detection.box = {parse_float(fields[2], "x"), parse_float(fields[3], "y"), parse_float(fields[4], "width"),
                         parse_float(fields[5], "height")};
        detection.confidence = parse_float(fields[6], "confidence");
        detection.class_id = static_cast<int>(parse_i64(fields[7], "class_id"));
        frame.detections.push_back(detection);
    }
    std::vector<DetectionFrame> result;
    result.reserve(grouped.size());
    for (auto& item : grouped)
        result.push_back(std::move(item.second));
    return result;
}

AutoFramingSettings settings_for_preset(const std::string& preset_id) {
    AutoFramingSettings settings = default_settings();
    const auto& preset = user_preset_for_id(preset_id.c_str());
    copy_preset(settings, preset);
    settings.pose_framing_mode = PoseFramingMode::Off;
    return sanitize_settings(settings);
}

EvaluationResult evaluate(const EvaluationConfig& config, const std::vector<GroundTruthSample>& ground_truth,
                          const std::vector<DetectionFrame>& detections) {
    if (!config.source_size.valid() || config.nominal_fps <= 0.0 || config.duration_ms < 0 ||
        config.intended_presenter_id.empty()) {
        throw std::runtime_error("Invalid evaluation configuration.");
    }

    std::unique_ptr<Tracker> tracker;
    if (config.settings.tracking_algorithm == TrackingAlgorithm::SimpleIou)
        tracker = std::make_unique<IouTracker>();
    else
        tracker = std::make_unique<ByteTrackTracker>(bytetrack_config_from_settings(config.settings));

    CropController crop_controller;
    EvaluationResult result;
    size_t detection_index = 0;
    int locked_track_id = -1;
    const double tick_ms = 1000.0 / config.nominal_fps;
    int64_t previous_tick_ms = -1;
    std::vector<PersonTrack> tracks;

    for (uint64_t tick_index = 0;; ++tick_index) {
        int64_t timestamp_ms = static_cast<int64_t>(std::llround(static_cast<double>(tick_index) * tick_ms));
        if (timestamp_ms > config.duration_ms)
            timestamp_ms = config.duration_ms;
        const bool lock_active = in_ranges(timestamp_ms, config.lock_ranges);
        if (!lock_active)
            locked_track_id = -1;

        bool updated = false;
        int64_t latest_update_ms = -1;
        while (detection_index < detections.size() && detections[detection_index].timestamp_ms <= timestamp_ms) {
            const auto& detection_frame = detections[detection_index];
            const auto options = tracker_options(lock_active, locked_track_id);
            tracks = tracker->update(detection_frame.detections,
                                     static_cast<uint64_t>(detection_frame.timestamp_ms) * 1000000ULL, options);
            latest_update_ms = detection_frame.timestamp_ms;
            updated = true;
            if (lock_active && locked_track_id < 0) {
                const PersonTrack* selected =
                    choose_target_track_for_lock(tracks, ground_truth, detection_frame.timestamp_ms, config);
                if (selected != nullptr)
                    locked_track_id = selected->id;
            }
            ++detection_index;
        }

        const auto options = tracker_options(lock_active, locked_track_id);
        if (!updated || latest_update_ms < timestamp_ms) {
            tracks = tracker->predict(static_cast<uint64_t>(timestamp_ms) * 1000000ULL, options);
        }
        if (lock_active && locked_track_id < 0) {
            const PersonTrack* selected = choose_target_track_for_lock(tracks, ground_truth, timestamp_ms, config);
            if (selected != nullptr)
                locked_track_id = selected->id;
        }
        if (lock_active)
            tracks = filter_locked(tracks, locked_track_id);

        const double dt = previous_tick_ms < 0 ? 1.0 / config.nominal_fps
                                               : static_cast<double>(timestamp_ms - previous_tick_ms) / 1000.0;
        const Rect crop = crop_controller.update(
            config.source_size,
            make_presenter_state(tracks, config.settings.tracking_mode, config.settings.pose_framing_mode, nullptr),
            config.settings, dt);
        EvaluatedFrame frame;
        frame.timestamp_ms = timestamp_ms;
        frame.crop = crop;
        frame.target_crop = crop_controller.target_crop();
        const PersonTrack* selected = choose_presenter_track(tracks);
        if (selected != nullptr) {
            frame.selected_track_id = selected->id;
            frame.selected_box = selected->box;
        }

        frame.target_truth = truth_for_person_at(ground_truth, config.intended_presenter_id, timestamp_ms);
        frame.target_visible = frame.target_truth && frame.target_truth->visible && frame.target_truth->box.valid();
        if (selected != nullptr) {
            const AssociationResult association = associate(selected->box, visible_truth_at(ground_truth, timestamp_ms),
                                                            config.source_size, config.thresholds);
            frame.ambiguous = association.ambiguous;
            if (association.matched && !association.ambiguous) {
                frame.associated_person_id = association.person_id;
                frame.target_associated = association.person_id == config.intended_presenter_id;
                frame.wrong_subject = frame.target_visible && association.person_id != config.intended_presenter_id;
            }
        }
        result.frames.push_back(std::move(frame));
        previous_tick_ms = timestamp_ms;
        if (timestamp_ms >= config.duration_ms)
            break;
    }

    result.metrics = compute_metrics(config, result.frames);
    return result;
}

void write_evaluation_outputs(const std::string& output_dir, const EvaluationResult& result,
                              const std::string& scenario_id, const std::string& preset_id,
                              const AutoFramingSettings& settings) {
    namespace fs = std::filesystem;
    fs::create_directories(output_dir);

    std::ofstream trace(fs::path(output_dir) / "crop_trace.csv");
    trace << "timestamp_ms,selected_track_id,selected_x,selected_y,selected_width,selected_height,crop_x,crop_y,crop_"
             "width,crop_height,target_crop_x,target_crop_y,target_crop_width,target_crop_height,associated_person_id,"
             "target_visible,target_associated,ambiguous\n";
    trace << std::fixed << std::setprecision(4);
    for (const auto& frame : result.frames) {
        trace << frame.timestamp_ms << ',' << frame.selected_track_id << ',';
        write_rect(trace, frame.selected_box);
        trace << ',';
        write_rect(trace, frame.crop);
        trace << ',';
        write_rect(trace, frame.target_crop);
        trace << ',' << frame.associated_person_id << ',' << (frame.target_visible ? "true" : "false") << ','
              << (frame.target_associated ? "true" : "false") << ',' << (frame.ambiguous ? "true" : "false") << '\n';
    }

    const auto& m = result.metrics;
    std::ofstream json(fs::path(output_dir) / "metrics.json");
    json << std::fixed << std::setprecision(8);
    json << "{\n"
         << "  \"schemaVersion\": 1,\n"
         << "  \"evaluatorVersion\": \"" << evaluator_version << "\",\n"
         << "  \"scenarioId\": \"" << scenario_id << "\",\n"
         << "  \"presetId\": \"" << preset_id << "\",\n"
         << "  \"evaluableSamples\": " << m.evaluable_samples << ",\n"
         << "  \"targetVisibleSamples\": " << m.target_visible_samples << ",\n"
         << "  \"targetAssociatedSamples\": " << m.target_associated_samples << ",\n"
         << "  \"ambiguousSamples\": " << m.ambiguous_samples << ",\n"
         << "  \"targetCoverage\": " << m.target_coverage << ",\n"
         << "  \"trackLossCount\": " << m.track_loss_count << ",\n"
         << "  \"unwantedSubjectSwitchCount\": " << m.unwanted_subject_switch_count << ",\n"
         << "  \"successfulReacquisitionCount\": " << m.successful_reacquisition_count << ",\n"
         << "  \"incorrectReacquisitionCount\": " << m.incorrect_reacquisition_count << ",\n"
         << "  \"reacquisitionLatencyMeanMs\": " << m.reacquisition_latency_mean_ms << ",\n"
         << "  \"reacquisitionLatencyP50Ms\": " << m.reacquisition_latency_p50_ms << ",\n"
         << "  \"reacquisitionLatencyP95Ms\": " << m.reacquisition_latency_p95_ms << ",\n"
         << "  \"horizontalTargetErrorMean\": " << m.horizontal_target_error_mean << ",\n"
         << "  \"horizontalTargetErrorP95\": " << m.horizontal_target_error_p95 << ",\n"
         << "  \"headroomErrorMean\": " << m.headroom_error_mean << ",\n"
         << "  \"headroomErrorP95\": " << m.headroom_error_p95 << ",\n"
         << "  \"subjectSizeErrorMean\": " << m.subject_size_error_mean << ",\n"
         << "  \"partialOutsideFraction\": " << m.partial_outside_fraction << ",\n"
         << "  \"headBoundaryRiskFraction\": " << m.head_boundary_risk_fraction << ",\n"
         << "  \"totalCropTravelNormalized\": " << m.total_crop_travel_normalized << ",\n"
         << "  \"stationaryCropTravelNormalized\": " << m.stationary_crop_travel_normalized << ",\n"
         << "  \"directionReversalCount\": " << m.direction_reversal_count << ",\n"
         << "  \"stationaryDirectionReversalCount\": " << m.stationary_direction_reversal_count << ",\n"
         << "  \"zoomOscillationCount\": " << m.zoom_oscillation_count << ",\n"
         << "  \"centerVelocityP95\": " << m.center_velocity_p95 << ",\n"
         << "  \"centerAccelerationP95\": " << m.center_acceleration_p95 << ",\n"
         << "  \"centerJerkP95\": " << m.center_jerk_p95 << ",\n"
         << "  \"targetCropJumpP95Normalized\": " << m.target_crop_jump_p95_normalized << ",\n"
         << "  \"targetCropJumpMaxNormalized\": " << m.target_crop_jump_max_normalized << ",\n"
         << "  \"currentCropJumpP95Normalized\": " << m.current_crop_jump_p95_normalized << ",\n"
         << "  \"currentCropJumpMaxNormalized\": " << m.current_crop_jump_max_normalized << "\n"
         << "}\n";

    std::ofstream settings_json(fs::path(output_dir) / "settings.json");
    settings_json << std::fixed << std::setprecision(8);
    settings_json << "{\n"
                  << "  \"schemaVersion\": 1,\n"
                  << "  \"presetId\": \"" << preset_id << "\",\n"
                  << "  \"trackingAlgorithm\": \"" << tracking_algorithm_to_string(settings.tracking_algorithm)
                  << "\",\n"
                  << "  \"trackingMode\": \"" << tracking_mode_to_string(settings.tracking_mode) << "\",\n"
                  << "  \"framingPreset\": \"" << framing_preset_to_string(settings.framing_preset) << "\",\n"
                  << "  \"trackingSensitivity\": \"" << tracking_sensitivity_to_string(settings.tracking_sensitivity)
                  << "\",\n"
                  << "  \"trackingSpeed\": " << settings.tracking_speed << ",\n"
                  << "  \"minZoom\": " << settings.min_zoom << ",\n"
                  << "  \"maxZoom\": " << settings.max_zoom << ",\n"
                  << "  \"detectionIntervalMs\": " << settings.detection_interval_ms << ",\n"
                  << "  \"deadZone\": " << settings.dead_zone << ",\n"
                  << "  \"detectionConfidence\": " << settings.detection_confidence << ",\n"
                  << "  \"detectorScoreFloor\": " << settings.detector_score_floor << ",\n"
                  << "  \"nmsThreshold\": " << settings.nms_threshold << ",\n"
                  << "  \"byteTrackHighThreshold\": " << settings.bytetrack_track_high_thresh << ",\n"
                  << "  \"byteTrackLowThreshold\": " << settings.bytetrack_track_low_thresh << ",\n"
                  << "  \"byteTrackNewTrackThreshold\": " << settings.bytetrack_new_track_thresh << ",\n"
                  << "  \"byteTrackMatchThreshold\": " << settings.bytetrack_match_thresh << ",\n"
                  << "  \"byteTrackBufferFrames\": " << settings.bytetrack_track_buffer_frames << ",\n"
                  << "  \"poseFramingMode\": \"" << pose_framing_mode_to_string(settings.pose_framing_mode) << "\"\n"
                  << "}\n";

    std::ofstream summary(fs::path(output_dir) / "summary.csv");
    summary << "metric,value\n";
    summary << "evaluable_samples," << m.evaluable_samples << '\n';
    summary << "ambiguous_samples," << m.ambiguous_samples << '\n';
    summary << "target_coverage," << m.target_coverage << '\n';
    summary << "track_loss_count," << m.track_loss_count << '\n';
    summary << "unwanted_subject_switch_count," << m.unwanted_subject_switch_count << '\n';
    summary << "reacquisition_latency_p50_ms," << m.reacquisition_latency_p50_ms << '\n';
    summary << "headroom_error_p95," << m.headroom_error_p95 << '\n';
    summary << "total_crop_travel_normalized," << m.total_crop_travel_normalized << '\n';
    summary << "stationary_direction_reversal_count," << m.stationary_direction_reversal_count << '\n';

    std::ofstream report(fs::path(output_dir) / "report.md");
    report << "# Framing benchmark report\n\n"
           << "- Scenario: `" << scenario_id << "`\n"
           << "- Preset: `" << preset_id << "`\n"
           << "- Evaluator: `" << evaluator_version << "`\n\n"
           << "| Metric | Value |\n| --- | ---: |\n"
           << "| Evaluable samples | " << m.evaluable_samples << " |\n"
           << "| Ambiguous samples | " << m.ambiguous_samples << " |\n"
           << "| Target coverage | " << std::setprecision(4) << m.target_coverage * 100.0 << "% |\n"
           << "| Track losses | " << m.track_loss_count << " |\n"
           << "| Unwanted switches | " << m.unwanted_subject_switch_count << " |\n"
           << "| Successful reacquisitions | " << m.successful_reacquisition_count << " |\n"
           << "| Incorrect reacquisitions | " << m.incorrect_reacquisition_count << " |\n"
           << "| Reacquisition p50 | " << m.reacquisition_latency_p50_ms << " ms |\n"
           << "| Horizontal error p95 | " << m.horizontal_target_error_p95 << " |\n"
           << "| Headroom error p95 | " << m.headroom_error_p95 << " |\n"
           << "| Partial-outside time | " << m.partial_outside_fraction * 100.0 << "% |\n"
           << "| Total crop travel | " << m.total_crop_travel_normalized << " |\n"
           << "| Direction reversals | " << m.direction_reversal_count << " |\n"
           << "| Zoom oscillations | " << m.zoom_oscillation_count << " |\n";
}

} // namespace autoframing::benchmark
