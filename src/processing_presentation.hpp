#pragma once

#include "directml_fallback.hpp"
#include "settings.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace autoframing {

struct ProcessingChoice {
    const char* value;
    const char* label;
    const char* locale_key;
    bool enabled;
};

inline std::vector<ProcessingChoice> processing_choices(bool private_lab, bool directml_available) {
    std::vector<ProcessingChoice> choices{
        {detector_backend_to_string(DetectorBackend::OnnxRuntimeCpu), "CPU", "Processing.Cpu", true},
        {detector_backend_to_string(DetectorBackend::OnnxRuntimeDirectMl),
         directml_available ? "GPU (experimental)" : "GPU (not available in this package)",
         directml_available ? "Processing.Gpu" : "Processing.GpuUnavailable", directml_available},
    };
    if (private_lab)
        choices.push_back(
            {detector_backend_to_string(DetectorBackend::Mock), "Mock (lab test)", "Processing.Mock", true});
    return choices;
}

inline std::string processing_line(DetectorBackend backend, DirectMlFallbackReason fallback, bool directml_available,
                                   std::string_view gpu) {
    switch (fallback) {
    case DirectMlFallbackReason::InitializationFailed:
        return directml_available ? "Processing: CPU - the GPU could not start"
                                  : "Processing: CPU - GPU processing is not available in this package";
    case DirectMlFallbackReason::RepeatedInferenceFailures:
        return "Processing: CPU - the GPU failed repeatedly";
    case DirectMlFallbackReason::None:
        break;
    }

    switch (backend) {
    case DetectorBackend::OnnxRuntimeCpu:
        return "Processing: CPU";
    case DetectorBackend::OnnxRuntimeDirectMl: {
        constexpr std::string_view gpu_prefix = "GPU: ";
        if (gpu.substr(0, gpu_prefix.size()) == gpu_prefix)
            gpu.remove_prefix(gpu_prefix.size());
        constexpr std::string_view unknown_gpu_prefix = "unknown (";
        if (gpu.empty() || gpu.substr(0, unknown_gpu_prefix.size()) == unknown_gpu_prefix)
            return "Processing: GPU (experimental)";
        return "Processing: GPU (experimental) - " + std::string(gpu);
    }
    case DetectorBackend::Mock:
    default:
        return "Processing: Mock (lab test)";
    }
}

constexpr double stale_detection_age_threshold_ms(uint32_t detection_interval_ms) {
    return std::max(500.0, static_cast<double>(detection_interval_ms) * 2.0);
}

constexpr bool waiting_for_captured_frame_status_due(uint64_t last_detection_ns, uint64_t last_source_frame_ns,
                                                     uint64_t now_ns, double threshold_ms) {
    const auto missing_or_stale = [now_ns, threshold_ms](uint64_t timestamp_ns) {
        return timestamp_ns == 0 ||
               (now_ns > timestamp_ns && static_cast<double>(now_ns - timestamp_ns) / 1000000.0 > threshold_ms);
    };
    return missing_or_stale(last_detection_ns) && missing_or_stale(last_source_frame_ns);
}

constexpr const char* processing_starting_detail(bool rebuilding) {
    return rebuilding ? "Restarting GPU processing after errors." : "Starting GPU processing.";
}

constexpr const char* processing_running_detail(DetectorBackend backend, DirectMlFallbackReason fallback) {
    if (fallback != DirectMlFallbackReason::None)
        return "Detecting on the CPU (GPU fallback).";
    return backend == DetectorBackend::OnnxRuntimeDirectMl ? "Detecting on the GPU." : "Detecting on the CPU.";
}

constexpr const char* processing_provider_line(DetectorBackend backend, DirectMlFallbackReason fallback) {
    if (fallback != DirectMlFallbackReason::None)
        return "ONNX Runtime provider: CPU (DirectML fallback)";

    switch (backend) {
    case DetectorBackend::OnnxRuntimeCpu:
        return "ONNX Runtime provider: CPU";
    case DetectorBackend::OnnxRuntimeDirectMl:
        return "ONNX Runtime provider: DirectML";
    case DetectorBackend::Mock:
    default:
        return "ONNX Runtime provider: none (mock)";
    }
}

} // namespace autoframing
