#pragma once

#include "onnx_session_threading.hpp"
#include "settings.hpp"

#include <array>
#include <string>
#include <unordered_map>

namespace autoframing {

enum class OnnxExecutionProvider {
    Cpu,
    DirectMl,
};

constexpr OnnxExecutionProvider onnx_execution_provider_for(DetectorBackend backend) {
    return backend == DetectorBackend::OnnxRuntimeDirectMl ? OnnxExecutionProvider::DirectMl
                                                           : OnnxExecutionProvider::Cpu;
}

constexpr const char* onnx_execution_provider_label(OnnxExecutionProvider provider) {
    return provider == OnnxExecutionProvider::DirectMl ? "ONNX Runtime DirectML (Experimental)" : "ONNX Runtime CPU";
}

constexpr const char* onnx_execution_provider_log_name(OnnxExecutionProvider provider) {
    return provider == OnnxExecutionProvider::DirectMl ? "directml" : "cpu";
}

struct OnnxSessionPlan {
    OnnxExecutionProvider provider;
    int intra_op_threads;
    int inter_op_threads;
    std::array<OnnxSessionConfigEntry, onnx_session_config_entries.size()> config_entries;
    bool request_high_thread_qos;
    bool disable_memory_pattern = false;
    bool sequential_execution = false;
    const char* provider_name = nullptr;
    std::unordered_map<std::string, std::string> provider_options{};
};

inline OnnxSessionPlan plan_onnx_session(OnnxExecutionProvider provider, int device_id,
                                         unsigned int hardware_concurrency) {
#ifdef _WIN32
    constexpr bool high_thread_qos = true;
#else
    constexpr bool high_thread_qos = false;
#endif

    OnnxSessionPlan plan{provider, onnx_intra_op_threads(hardware_concurrency), onnx_inter_op_threads,
                         onnx_session_config_entries, high_thread_qos};
    if (provider == OnnxExecutionProvider::DirectMl) {
        plan.disable_memory_pattern = true;
        plan.sequential_execution = true;
        plan.provider_name = "DML";
        plan.provider_options.emplace("device_id", std::to_string(device_id));
    }
    return plan;
}

inline std::string onnx_session_threading_message(const char* session, const OnnxSessionPlan& plan) {
    return std::string("ONNX session threading: session=") + session +
           " provider=" + onnx_execution_provider_log_name(plan.provider) +
           " intra_op=" + std::to_string(plan.intra_op_threads) + " inter_op=" + std::to_string(plan.inter_op_threads) +
           " force_spinning_stop=1" + (plan.request_high_thread_qos ? " thread_qos=high" : "");
}

inline std::string onnx_provider_initialization_error(OnnxExecutionProvider provider, const std::string& detail) {
    if (provider != OnnxExecutionProvider::DirectMl)
        return detail;

    std::string message =
        "ONNX Runtime DirectML initialization failed. The DirectML execution provider, DirectML.dll, or another "
        "DirectML runtime dependency may be missing, or the selected device may not support DirectML. Switch Detector "
        "Backend back to ONNX Runtime CPU or install a DirectML-enabled ONNX Runtime package. Detail: ";
    message += detail.empty() ? "unknown error" : detail;
    return message;
}

} // namespace autoframing
