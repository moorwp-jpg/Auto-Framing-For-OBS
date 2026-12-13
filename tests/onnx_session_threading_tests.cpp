#include "onnx_session_threading.hpp"

#include <string_view>

using namespace autoframing;

int main() {
    static_assert(onnx_intra_op_threads(0) == 1);
    static_assert(onnx_intra_op_threads(1) == 1);
    static_assert(onnx_intra_op_threads(4) == 4);
    static_assert(onnx_intra_op_threads(20) == 4);
    static_assert(onnx_inter_op_threads == 1);
    static_assert(onnx_session_config_entries.size() == 1);
    static_assert(std::string_view(onnx_session_config_entries.front().key) == "session.force_spinning_stop");
    static_assert(std::string_view(onnx_session_config_entries.front().value) == "1");
    for (const auto& entry : onnx_session_config_entries) {
        if (std::string_view(entry.key).find("allow_spinning") != std::string_view::npos)
            return 1;
    }
    return 0;
}
