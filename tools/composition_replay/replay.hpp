#pragma once

#include "crop_controller.hpp"
#include "runtime_observation.hpp"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <istream>
#include <limits>
#include <locale>
#include <map>
#include <ostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace autoframing::composition_replay {

inline std::vector<std::string> csv_cells(const std::string& line) {
    std::vector<std::string> cells;
    std::string cell;
    bool quoted = false;
    bool closed = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (quoted) {
            if (ch == '"') {
                if (i + 1 < line.size() && line[i + 1] == '"') {
                    cell += '"';
                    ++i;
                } else {
                    quoted = false;
                    closed = true;
                }
            } else {
                cell += ch;
            }
        } else if (ch == ',') {
            cells.push_back(std::move(cell));
            cell.clear();
            closed = false;
        } else if (ch == '"' && cell.empty() && !closed) {
            quoted = true;
        } else {
            if (closed || ch == '"')
                throw std::runtime_error("Malformed CSV quoting");
            cell += ch;
        }
    }
    if (quoted)
        throw std::runtime_error("Unclosed CSV quote");
    cells.push_back(std::move(cell));
    return cells;
}

class CsvReader {
  public:
    CsvReader(std::istream& input, const std::string& header) : input_(input) {
        std::string line;
        if (!read_line(line) || line != header)
            throw std::runtime_error("Unexpected session CSV header");
        const auto names = csv_cells(header);
        for (size_t i = 0; i < names.size(); ++i)
            columns_.emplace(names[i], i);
    }

    bool next() {
        std::string line;
        if (!read_line(line))
            return false;
        cells_ = csv_cells(line);
        if (cells_.size() != columns_.size())
            throw std::runtime_error("Incorrect session CSV column count");
        return true;
    }

    const std::string& text(const std::string& name) const { return cells_.at(columns_.at(name)); }

    template <typename T> T number(const std::string& name) const {
        const auto& value = text(name);
        if constexpr (std::is_same_v<T, bool>) {
            if (value != "0" && value != "1")
                throw std::runtime_error("Invalid boolean column: " + name);
            return value == "1";
        } else {
            T result{};
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
                throw std::runtime_error("Invalid numeric column: " + name);
            if constexpr (std::is_floating_point_v<T>) {
                if (!std::isfinite(result))
                    throw std::runtime_error("Non-finite column: " + name);
            }
            return result;
        }
    }

    Rect rect(const std::string& prefix) const {
        return {number<float>(prefix + "x"), number<float>(prefix + "y"), number<float>(prefix + "width"),
                number<float>(prefix + "height")};
    }

  private:
    bool read_line(std::string& line) {
        if (!std::getline(input_, line)) {
            if (!input_.eof())
                throw std::runtime_error("Session CSV read failed");
            return false;
        }
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        return true;
    }
    std::istream& input_;
    std::map<std::string, size_t> columns_;
    std::vector<std::string> cells_;
};

template <typename T>
T enum_value(const std::string& value, std::initializer_list<std::pair<std::string_view, T>> choices) {
    for (const auto& choice : choices)
        if (value == choice.first)
            return choice.second;
    throw std::runtime_error("Unknown session enum value");
}

inline PresenterState read_presenter(const CsvReader& r) {
    PresenterState p;
    p.kind =
        enum_value<PresenterSubjectKind>(r.text("subject_kind"), {{"None", PresenterSubjectKind::None},
                                                                  {"SingleTrack", PresenterSubjectKind::SingleTrack},
                                                                  {"Group", PresenterSubjectKind::Group}});
    p.track_id = r.number<int>("track_id");
    p.subject_box = r.rect("replay_subject_");
    p.edges = {r.number<bool>("touches_left"), r.number<bool>("touches_top"), r.number<bool>("touches_right"),
               r.number<bool>("touches_bottom")};
    p.motion = {r.number<bool>("motion_valid"), r.number<float>("velocity_x"), r.number<float>("velocity_y"),
                r.number<float>("velocity_width"), r.number<float>("velocity_height")};
    p.pose_usable = r.number<bool>("pose_usable");
    auto& a = p.pose_anchor;
    a.valid = r.number<bool>("replay_anchor_valid");
    a.method = enum_value<PoseAnchorMethod>(r.text("replay_anchor_method"),
                                            {{"FaceAndShoulders", PoseAnchorMethod::FaceAndShoulders},
                                             {"FaceOnly", PoseAnchorMethod::FaceOnly},
                                             {"ShouldersEstimatedHead", PoseAnchorMethod::ShouldersEstimatedHead},
                                             {"PoseBoxFallback", PoseAnchorMethod::PoseBoxFallback},
                                             {"TrackBoxFallback", PoseAnchorMethod::TrackBoxFallback}});
    a.anchor_x = r.number<float>("replay_anchor_x");
    a.anchor_y = r.number<float>("replay_anchor_y");
    a.estimated_head_top = r.number<float>("replay_anchor_head_top");
    a.shoulder_width = r.number<float>("replay_anchor_shoulder_width");
    a.confidence = r.number<float>("anchor_confidence");
    a.head_center_x = r.number<float>("anchor_head_x");
    a.head_center_y = r.number<float>("anchor_head_y");
    auto& b = a.body;
    b.derived = r.number<bool>("body_valid");
    b.person_confidence = r.number<float>("person_confidence");
    const auto region = [&](const std::string& prefix) {
        return PoseBodyRegion{r.number<float>(prefix + "_x"), r.number<float>(prefix + "_y"),
                              r.number<float>(prefix + "_confidence"), r.number<uint32_t>(prefix + "_count"),
                              r.number<bool>(prefix + "_visible")};
    };
    b.head = region("head");
    b.shoulders = region("shoulders");
    b.hips = region("hips");
    b.knees = region("knees");
    b.ankles = region("ankles");
    b.shoulder_width = r.number<float>("shoulder_width");
    b.hip_width = r.number<float>("hip_width");
    b.torso_length = r.number<float>("torso_length");
    b.facing_offset = r.number<float>("facing_offset");
    b.facing = enum_value<PoseFacing>(r.text("facing"), {{"Unknown", PoseFacing::Unknown},
                                                         {"Front", PoseFacing::Front},
                                                         {"Left", PoseFacing::Left},
                                                         {"Right", PoseFacing::Right},
                                                         {"Away", PoseFacing::Away}});
    auto& e = p.body_estimate;
    e.posture = enum_value<PresenterPosture>(r.text("posture"), {{"Unknown", PresenterPosture::Unknown},
                                                                 {"Standing", PresenterPosture::Standing},
                                                                 {"Seated", PresenterPosture::Seated},
                                                                 {"Crouched", PresenterPosture::Crouched}});
    e.posture_measured = r.number<bool>("posture_measured");
    e.knee_drop = r.number<double>("knee_drop");
    e.scale_valid = r.number<bool>("scale_valid");
    e.scale_px = r.number<double>("scale_px");
    e.scale_source =
        enum_value<PresenterScaleSource>(r.text("scale_source"), {{"None", PresenterScaleSource::None},
                                                                  {"Shoulders", PresenterScaleSource::Shoulders},
                                                                  {"Torso", PresenterScaleSource::Torso}});
    e.scale_age_ms = r.number<double>("scale_age_ms");
    e.apparent_extent = r.number<double>("apparent_extent");
    return p;
}

struct Input {
    unsigned schema_version = 5;
    uint64_t sample_sequence = 0;
    uint64_t observation_timestamp_ns = 0;
    std::string session_id;
    Size source;
    PresenterState presenter;
    RuntimeObservationCropReplay replay;
    Rect recorded_current;
    Rect recorded_target;

    AutoFramingSettings settings() const {
        auto result = default_settings();
        result.framing_preset = replay.framing_preset;
        result.min_zoom = replay.min_zoom;
        result.max_zoom = replay.max_zoom;
        result.dead_zone = replay.dead_zone;
        result.tracking_speed = replay.tracking_speed;
        return result;
    }
};

inline const std::string& legacy_v3_header() {
    static const std::string header =
        presenter_state_csv_header().substr(0, presenter_state_csv_header().find(",replay_steady_has_key"));
    return header;
}

inline const std::string& legacy_v4_header() {
    static const std::string header =
        presenter_state_csv_header().substr(0, presenter_state_csv_header().find(",replay_steady_front_seen"));
    return header;
}

inline std::vector<Input> read_session(std::istream& v1, std::istream& sidecar_stream, unsigned version = 5) {
    if (version != 3 && version != 4 && version != 5)
        throw std::runtime_error("Expected presenter schema 3, 4 or 5");
    const auto& header = version == 3   ? legacy_v3_header()
                         : version == 4 ? legacy_v4_header()
                                        : presenter_state_csv_header();
    CsvReader sidecar(sidecar_stream, header);
    std::map<uint64_t, Input> paired;
    while (sidecar.next()) {
        if (sidecar.number<unsigned>("schema_version") != version)
            throw std::runtime_error("Incorrect presenter schema version");
        Input row;
        row.schema_version = version;
        row.sample_sequence = sidecar.number<uint64_t>("sample_sequence");
        row.observation_timestamp_ns = sidecar.number<uint64_t>("observation_timestamp_ns");
        row.session_id = sidecar.text("session_id");
        row.presenter = read_presenter(sidecar);
        auto& replay = row.replay;
        replay.crop_update_sequence = sidecar.number<uint64_t>("replay_crop_update_sequence");
        replay.had_crop = sidecar.number<bool>("replay_had_crop");
        replay.tick_seconds = sidecar.number<float>("replay_tick_seconds");
        replay.framing_preset =
            enum_value<FramingPreset>(sidecar.text("replay_framing_preset"), {{"Tight", FramingPreset::Tight},
                                                                              {"Balanced", FramingPreset::Balanced},
                                                                              {"Headroom", FramingPreset::Headroom},
                                                                              {"FullBody", FramingPreset::FullBody}});
        replay.min_zoom = sidecar.number<double>("replay_min_zoom");
        replay.max_zoom = sidecar.number<double>("replay_max_zoom");
        replay.dead_zone = sidecar.number<double>("replay_dead_zone");
        replay.tracking_speed = sidecar.number<double>("replay_tracking_speed");
        replay.prev_current = sidecar.rect("replay_prev_current_");
        replay.prev_target = sidecar.rect("replay_prev_target_");
        if (version >= 4) {
            auto& steady = replay.steady;
            steady.has_key = sidecar.number<bool>("replay_steady_has_key");
            steady.key = sidecar.number<double>("replay_steady_key");
            steady.has_offsets = sidecar.number<bool>("replay_steady_has_offsets");
            steady.offset_x = sidecar.number<double>("replay_steady_offset_x");
            steady.shoulder_ratio = sidecar.number<double>("replay_steady_shoulder_ratio");
            steady.weight = sidecar.number<double>("replay_steady_weight");
            steady.since = sidecar.number<double>("replay_steady_since");
            steady.has_held = sidecar.number<bool>("replay_steady_has_held");
            steady.held_width = sidecar.number<double>("replay_steady_held_width");
            if (version == 5)
                steady.front_seen = sidecar.number<bool>("replay_steady_front_seen");
        }
        if (!paired.emplace(row.sample_sequence, std::move(row)).second)
            throw std::runtime_error("Duplicate sidecar sample_sequence");
    }
    CsvReader canonical(v1, runtime_observation_csv_header());
    std::vector<Input> rows;
    uint64_t previous_update = 0;
    while (canonical.next()) {
        if (canonical.number<int>("schema_version") != 1)
            throw std::runtime_error("Expected observation schema 1");
        const auto sequence = canonical.number<uint64_t>("sample_sequence");
        auto found = paired.find(sequence);
        if (found == paired.end())
            throw std::runtime_error("Missing sidecar pair for v1 sample_sequence");
        Input row = std::move(found->second);
        paired.erase(found);
        if (row.session_id != canonical.text("session_id") ||
            row.observation_timestamp_ns != canonical.number<uint64_t>("observation_timestamp_ns"))
            throw std::runtime_error("Mismatched observation pair identity");
        if (row.replay.crop_update_sequence <= previous_update)
            throw std::runtime_error("crop_update_sequence must strictly increase");
        previous_update = row.replay.crop_update_sequence;
        row.source = {static_cast<float>(canonical.number<uint32_t>("source_width")),
                      static_cast<float>(canonical.number<uint32_t>("source_height"))};
        row.recorded_current = canonical.rect("current_crop_");
        row.recorded_target = canonical.rect("target_crop_");
        rows.push_back(std::move(row));
    }
    if (!paired.empty())
        throw std::runtime_error("Sidecar row has no v1 pair");
    if (rows.empty())
        throw std::runtime_error("Empty observation session");
    return rows;
}

enum class Mode { OneStep, Free };

struct SettingsOverrides {
    std::optional<FramingPreset> framing_preset;
    std::optional<double> max_zoom;
    std::optional<double> tracking_speed;

    bool any() const { return framing_preset || max_zoom || tracking_speed; }

    bool parse(const std::string& name, const std::string& value) {
        if (name == "--framing-preset") {
            if (framing_preset)
                throw std::runtime_error("Duplicate framing preset override");
            framing_preset = enum_value<FramingPreset>(value, {{"Headroom", FramingPreset::Headroom},
                                                               {"Tight", FramingPreset::Tight},
                                                               {"Balanced", FramingPreset::Balanced},
                                                               {"FullBody", FramingPreset::FullBody}});
        } else if (name == "--max-zoom" || name == "--tracking-speed") {
            auto& option = name == "--max-zoom" ? max_zoom : tracking_speed;
            if (option)
                throw std::runtime_error("Duplicate numeric override");
            double number = 0;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || !std::isfinite(number))
                throw std::runtime_error("Expected a finite numeric override");
            option = number;
        } else {
            return false;
        }
        return true;
    }

    void validate(Mode mode) const {
        if (mode == Mode::OneStep && any())
            throw std::runtime_error("Settings overrides require free mode");
        if ((max_zoom && !std::isfinite(*max_zoom)) || (tracking_speed && !std::isfinite(*tracking_speed)))
            throw std::runtime_error("Expected a finite numeric override");
    }

    void apply(AutoFramingSettings& settings) const {
        if (framing_preset)
            settings.framing_preset = *framing_preset;
        if (max_zoom)
            settings.max_zoom = *max_zoom;
        if (tracking_speed)
            settings.tracking_speed = *tracking_speed;
    }
};

struct Result {
    uint64_t sample_sequence = 0;
    uint64_t crop_update_sequence = 0;
    bool reseeded = false;
    bool reset = false;
    CropTargetDiagnostics diagnostics;
    Rect target;
    Rect current;
};

class Replay {
  public:
    explicit Replay(Mode mode, SettingsOverrides overrides = {}) : mode_(mode), overrides_(overrides) {
        overrides_.validate(mode_);
    }
    Result update(const Input& input) {
        if (mode_ == Mode::OneStep && input.schema_version != 5)
            throw std::runtime_error("Onestep replay requires presenter schema 5");
        const auto& state = input.replay;
        if (previous_update_ != 0 && state.crop_update_sequence <= previous_update_)
            throw std::runtime_error("Replay update sequence is not increasing");
        Result result;
        result.sample_sequence = input.sample_sequence;
        result.crop_update_sequence = state.crop_update_sequence;
        if (!state.had_crop) {
            controller_.reset();
            result.reset = true;
        } else if (mode_ == Mode::OneStep) {
            controller_.restore(state.prev_current, state.prev_target, state.steady);
            result.reseeded = true;
        }
        const uint64_t k =
            mode_ == Mode::Free && previous_update_ != 0 ? state.crop_update_sequence - previous_update_ : 1;
        auto settings = input.settings();
        overrides_.apply(settings);
        for (uint64_t i = 0; i < k; ++i)
            controller_.update(input.source, input.presenter, settings, static_cast<double>(state.tick_seconds));
        previous_update_ = state.crop_update_sequence;
        result.diagnostics = controller_.target_diagnostics();
        result.current = controller_.current_crop();
        result.target = controller_.target_crop();
        return result;
    }

  private:
    Mode mode_;
    SettingsOverrides overrides_;
    CropController controller_;
    uint64_t previous_update_ = 0;
};

inline const char* output_header() {
    return "sample_sequence,crop_update_sequence,reseeded,reset,branch,intent_x,intent_y,intent_width,intent_height,"
           "raw_target_x,raw_target_y,raw_target_width,raw_target_height,target_x,target_y,target_width,target_height,"
           "current_x,current_y,current_width,current_height";
}

inline void write_result(std::ostream& out, const Result& result) {
    out.imbue(std::locale::classic());
    out << std::defaultfloat << std::setprecision(std::numeric_limits<float>::max_digits10);
    const char* branch = result.diagnostics.branch == CropTargetBranch::Pose  ? "pose"
                         : result.diagnostics.branch == CropTargetBranch::Box ? "box"
                                                                              : "none";
    out << result.sample_sequence << ',' << result.crop_update_sequence << ',' << result.reseeded << ',' << result.reset
        << ',' << branch;
    for (const auto& r : {result.diagnostics.intent, result.diagnostics.raw_target, result.target, result.current})
        out << ',' << r.x << ',' << r.y << ',' << r.width << ',' << r.height;
    out << '\n';
}
} // namespace autoframing::composition_replay
