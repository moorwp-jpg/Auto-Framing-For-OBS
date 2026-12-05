#pragma once

#include "inference_provider.hpp"
#include "onnx_thread_qos.hpp"

#include <onnxruntime_cxx_api.h>

namespace autoframing {

inline Ort::SessionOptions make_onnx_session_options(const OnnxSessionPlan& plan) {
    Ort::SessionOptions options;
    options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    options.SetIntraOpNumThreads(plan.intra_op_threads);
    options.SetInterOpNumThreads(plan.inter_op_threads);
    for (const auto& entry : plan.config_entries)
        options.AddConfigEntry(entry.key, entry.value);
#ifdef _WIN32
    if (plan.request_high_thread_qos)
        configure_onnx_thread_qos(options);
#endif
    if (plan.disable_memory_pattern)
        options.DisableMemPattern();
    if (plan.sequential_execution)
        options.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
    if (plan.provider_name != nullptr)
        options.AppendExecutionProvider(plan.provider_name, plan.provider_options);
    return options;
}

} // namespace autoframing
