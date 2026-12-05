#include "replay.hpp"

#include <fstream>
#include <iostream>

int main(int argc, char** argv) {
    using namespace autoframing;
    try {
        const std::string usage =
            "Usage: identity_replay --session DIR --out CSV --report JSON "
            "[--lock-mode recorded|off|auto_lock_first_subject|manual] [--auto-lock-rules off|on]";
        std::map<std::string, std::filesystem::path> args;
        identity_replay::Options options;
        bool have_lock_mode = false;
        bool have_rules = false;
        if (argc < 7 || argc % 2 == 0)
            throw std::runtime_error(usage);
        for (int i = 1; i < argc; i += 2) {
            const std::string option = argv[i];
            const std::string value = argv[i + 1];
            if (option == "--lock-mode" && !have_lock_mode) {
                have_lock_mode = true;
                if (value == "off")
                    options.lock_mode = SubjectLockMode::Off;
                else if (value == "auto_lock_first_subject")
                    options.lock_mode = SubjectLockMode::AutoLockFirstSubject;
                else if (value == "manual")
                    options.lock_mode = SubjectLockMode::Manual;
                else if (value != "recorded")
                    throw std::runtime_error(usage);
                continue;
            }
            if (option == "--auto-lock-rules" && !have_rules && (value == "off" || value == "on")) {
                have_rules = true;
                options.auto_lock_rules = value == "on";
                continue;
            }
            if ((option != "--session" && option != "--out" && option != "--report") || value.empty() ||
                !args.emplace(option, argv[i + 1]).second)
                throw std::runtime_error(usage);
        }
        if (args.size() != 3)
            throw std::runtime_error(usage);
        const auto& session = args.at("--session");
        const auto live_path = session / runtime_observation_csv_filename;
        const auto presenter_path = session / presenter_state_csv_filename;
        const auto identity_path = session / identity_state_csv_filename;
        const auto& csv_path = args.at("--out");
        const auto& report_path = args.at("--report");
        const auto same_path = [](const auto& a, const auto& b) {
            return std::filesystem::weakly_canonical(a) == std::filesystem::weakly_canonical(b) ||
                   (std::filesystem::exists(a) && std::filesystem::exists(b) && std::filesystem::equivalent(a, b));
        };
        if (same_path(csv_path, report_path))
            throw std::runtime_error("Replay CSV and report must have distinct paths");
        for (const auto& input : {live_path, presenter_path, identity_path}) {
            if (same_path(input, csv_path) || same_path(input, report_path))
                throw std::runtime_error("Replay output cannot overwrite session input");
        }
        std::ifstream live(live_path, std::ios::binary);
        std::ifstream presenter(presenter_path, std::ios::binary);
        std::ifstream identity(identity_path, std::ios::binary);
        if (!live || !presenter || !identity)
            throw std::runtime_error("Cannot open all three session CSV files");
        std::ofstream csv(csv_path, std::ios::binary);
        if (!csv)
            throw std::runtime_error("Cannot open replay CSV");
        const auto result = identity_replay::replay(live, presenter, identity, csv, options);
        csv.close();
        if (!csv)
            throw std::runtime_error("Cannot finalize replay CSV");
        std::ofstream report(report_path, std::ios::binary);
        if (!report)
            throw std::runtime_error("Cannot open replay report");
        identity_replay::write_report(report, result);
        report.close();
        if (!report)
            throw std::runtime_error("Cannot finalize replay report");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "identity_replay: " << error.what() << '\n';
        return 1;
    }
}
