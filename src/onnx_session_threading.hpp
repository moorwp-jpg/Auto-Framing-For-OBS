#pragma once

#include <algorithm>
#include <array>

namespace autoframing {

constexpr int onnx_intra_op_threads(unsigned int hardware_concurrency) {
    return static_cast<int>(std::max(1u, std::min(4u, hardware_concurrency)));
}

inline constexpr int onnx_inter_op_threads = 1;

struct OnnxSessionConfigEntry {
    const char* key;
    const char* value;
};

inline constexpr std::array<OnnxSessionConfigEntry, 1> onnx_session_config_entries{{
    {"session.force_spinning_stop", "1"},
}};

} // namespace autoframing
