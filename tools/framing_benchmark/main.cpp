#include "benchmark.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

std::unordered_map<std::string, std::string> parse_args(int argc, char** argv) {
    std::unordered_map<std::string, std::string> args;
    for (int i = 1; i < argc; ++i) {
        const std::string key = argv[i];
        if (key.rfind("--", 0) != 0 || i + 1 >= argc) {
            throw std::runtime_error("Arguments must use --name value pairs.");
        }
        args[key.substr(2)] = argv[++i];
    }
    return args;
}

const std::string& require(const std::unordered_map<std::string, std::string>& args, const std::string& key) {
    const auto it = args.find(key);
    if (it == args.end() || it->second.empty()) {
        throw std::runtime_error("Missing required argument --" + key);
    }
    return it->second;
}

bool valid_identifier(const std::string& value) {
    return !value.empty() && std::all_of(value.begin(), value.end(), [](unsigned char ch) {
        return std::islower(ch) != 0 || std::isdigit(ch) != 0 || ch == '_' || ch == '-';
    });
}

bool supported_preset(const std::string& preset_id) {
    return std::any_of(std::begin(autoframing::user_presets), std::end(autoframing::user_presets),
                       [&preset_id](const autoframing::UserPresetDefinition& preset) {
                           return preset_id == preset.id &&
                                  preset.tracking_algorithm == autoframing::TrackingAlgorithm::ByteTrack &&
                                  preset.tracking_mode == autoframing::TrackingMode::Presenter &&
                                  preset.pose_framing_mode == autoframing::PoseFramingMode::Off;
                       });
}

std::vector<autoframing::benchmark::TimeRange> parse_ranges(const std::string& text) {
    std::vector<autoframing::benchmark::TimeRange> ranges;
    if (text.empty())
        return ranges;
    size_t start = 0;
    while (start < text.size()) {
        const size_t separator = text.find(';', start);
        const std::string token =
            text.substr(start, separator == std::string::npos ? std::string::npos : separator - start);
        const size_t dash = token.find('-');
        if (dash == std::string::npos)
            throw std::runtime_error("Invalid range token: " + token);
        autoframing::benchmark::TimeRange range;
        range.start_ms = std::stoll(token.substr(0, dash));
        range.end_ms = std::stoll(token.substr(dash + 1));
        if (range.start_ms < 0 || range.end_ms < range.start_ms)
            throw std::runtime_error("Invalid range token: " + token);
        ranges.push_back(range);
        if (separator == std::string::npos)
            break;
        start = separator + 1;
    }
    return ranges;
}

std::string optional(const std::unordered_map<std::string, std::string>& args, const std::string& key) {
    const auto it = args.find(key);
    return it == args.end() ? std::string{} : it->second;
}

} // namespace

int main(int argc, char** argv) {
    try {
        const auto args = parse_args(argc, argv);
        const std::string scenario_id = require(args, "scenario-id");
        const std::string preset_id = require(args, "preset");
        if (!valid_identifier(scenario_id))
            throw std::runtime_error("--scenario-id must contain only lowercase letters, digits, '_' or '-'.");
        if (!supported_preset(preset_id)) {
            throw std::runtime_error("--preset must name a known Presenter + ByteTrack + pose-off preset for P15-02: " +
                                     preset_id);
        }

        autoframing::benchmark::EvaluationConfig config;
        config.source_size.width = std::stof(require(args, "width"));
        config.source_size.height = std::stof(require(args, "height"));
        config.nominal_fps = std::stod(require(args, "fps"));
        config.duration_ms = std::stoll(require(args, "duration-ms"));
        config.intended_presenter_id = require(args, "target-id");
        config.settings = autoframing::benchmark::settings_for_preset(preset_id);
        config.lock_ranges = parse_ranges(optional(args, "lock-ranges"));
        config.stationary_ranges = parse_ranges(optional(args, "stationary-ranges"));
        config.excluded_ranges = parse_ranges(optional(args, "excluded-ranges"));

        const auto ground_truth = autoframing::benchmark::read_ground_truth_csv(require(args, "ground-truth"));
        const auto detections = autoframing::benchmark::read_detection_csv(require(args, "detections"));
        const auto result = autoframing::benchmark::evaluate(config, ground_truth, detections);
        autoframing::benchmark::write_evaluation_outputs(require(args, "output-dir"), result, scenario_id, preset_id,
                                                         config.settings);

        std::cout << "Scenario: " << scenario_id << '\n'
                  << "Target coverage: " << result.metrics.target_coverage * 100.0 << "%\n"
                  << "Track losses: " << result.metrics.track_loss_count << '\n'
                  << "Unwanted switches: " << result.metrics.unwanted_subject_switch_count << '\n';
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "framing_benchmark: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
