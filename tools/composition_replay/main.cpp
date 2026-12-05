#include "replay.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>

int main(int argc, char** argv) {
    using namespace autoframing::composition_replay;
    try {
        std::filesystem::path session, output;
        std::string mode;
        SettingsOverrides overrides;
        for (int i = 1; i < argc; i += 2) {
            if (i + 1 >= argc)
                throw std::runtime_error("Expected --session DIR --mode onestep|free --out CSV");
            const std::string arg = argv[i];
            if (arg == "--session" && session.empty())
                session = argv[i + 1];
            else if (arg == "--mode" && mode.empty())
                mode = argv[i + 1];
            else if (arg == "--out" && output.empty())
                output = argv[i + 1];
            else if (!overrides.parse(arg, argv[i + 1]))
                throw std::runtime_error("Unknown or duplicate argument");
        }
        if (session.empty() || output.empty() || (mode != "onestep" && mode != "free"))
            throw std::runtime_error("Expected --session DIR --mode onestep|free --out CSV");
        const Mode replay_mode = mode == "onestep" ? Mode::OneStep : Mode::Free;
        overrides.validate(replay_mode);
        const auto v1_path = session / autoframing::runtime_observation_csv_filename;
        const auto v3_path = session / "presenter_state_v3.csv";
        const auto v4_path = session / "presenter_state_v4.csv";
        const auto v5_path = session / autoframing::presenter_state_csv_filename;
        const bool has_v3 = std::filesystem::exists(v3_path);
        const bool has_v4 = std::filesystem::exists(v4_path);
        const bool has_v5 = std::filesystem::exists(v5_path);
        if (has_v3 + has_v4 + has_v5 != 1)
            throw std::runtime_error("Session must contain exactly one v3, v4 or v5 sidecar");
        if (!has_v5 && replay_mode == Mode::OneStep)
            throw std::runtime_error("Onestep replay requires presenter schema 5");
        for (const auto& path : {v1_path, v3_path, v4_path, v5_path})
            if (std::filesystem::absolute(output).lexically_normal() ==
                std::filesystem::absolute(path).lexically_normal())
                throw std::runtime_error("Replay output must not overwrite a session input");
        const auto& sidecar_path = has_v5 ? v5_path : has_v4 ? v4_path : v3_path;
        std::ifstream v1(v1_path), sidecar(sidecar_path);
        if (!v1 || !sidecar)
            throw std::runtime_error("Cannot open observation/sidecar pair");
        const auto rows = read_session(v1, sidecar, has_v5 ? 5 : has_v4 ? 4 : 3);
        std::ofstream out(output);
        if (!out)
            throw std::runtime_error("Cannot open replay output");
        out << output_header() << '\n';
        Replay replay(replay_mode, overrides);
        for (const auto& row : rows)
            write_result(out, replay.update(row));
        out.close();
        if (!out)
            throw std::runtime_error("Replay output write failed");
        std::cout << "Replayed " << rows.size() << " rows (" << mode << ")\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "composition_replay: " << error.what() << '\n';
        return 1;
    }
}
