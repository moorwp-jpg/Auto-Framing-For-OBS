#pragma once

#include "thread_qos.hpp"

#ifdef _WIN32
#include <onnxruntime_cxx_api.h>

#include <type_traits>
#endif

namespace autoframing {

#ifdef _WIN32
inline void configure_onnx_thread_qos(Ort::SessionOptions& options) {
    static_assert(std::is_same_v<OrtThreadWorkerFn, void (*)(void*)>);
    options.SetCustomCreateThreadFn([](void*, OrtThreadWorkerFn worker, void* parameter) {
        return static_cast<OrtCustomThreadHandle>(start_high_qos_thread(worker, parameter));
    });
    options.SetCustomJoinThreadFn([](OrtCustomThreadHandle handle) {
        join_high_qos_thread(const_cast<void*>(static_cast<const void*>(handle)));
    });
}

inline constexpr char onnx_thread_qos_log_suffix[] = " thread_qos=high";
#else
inline constexpr char onnx_thread_qos_log_suffix[] = "";
#endif

} // namespace autoframing
