#include "inference_provider.hpp"

#include <array>
#include <iostream>
#include <string>
#include <string_view>

using namespace autoframing;

int main() {
    using Provider = OnnxExecutionProvider;
    constexpr auto cpu = Provider::Cpu;
    constexpr auto dml = Provider::DirectMl;
    static_assert(onnx_execution_provider_for(DetectorBackend::Mock) == cpu);
    static_assert(onnx_execution_provider_for(DetectorBackend::OnnxRuntimeCpu) == cpu);
    static_assert(onnx_execution_provider_for(DetectorBackend::OnnxRuntimeDirectMl) == dml);
    static_assert(std::string_view(onnx_execution_provider_label(cpu)) == "ONNX Runtime CPU");
    static_assert(std::string_view(onnx_execution_provider_label(dml)) == "ONNX Runtime DirectML (Experimental)");
    static_assert(std::string_view(onnx_execution_provider_log_name(cpu)) == "cpu");
    static_assert(std::string_view(onnx_execution_provider_log_name(dml)) == "directml");

#ifdef _WIN32
    constexpr bool high_qos = true;
    constexpr const char* qos_suffix = " thread_qos=high";
#else
    constexpr bool high_qos = false;
    constexpr const char* qos_suffix = "";
#endif

    constexpr std::array<unsigned int, 4> hardware_counts{0, 1, 4, 20};
    constexpr std::array<int, 4> expected_intra_op_threads{1, 1, 4, 4};
    for (const auto provider : {cpu, dml}) {
        const bool directml = provider == dml;
        for (const int device_id : {0, 1}) {
            for (size_t index = 0; index < hardware_counts.size(); ++index) {
                const auto plan = plan_onnx_session(provider, device_id, hardware_counts[index]);
                const int intra_op_threads = expected_intra_op_threads[index];
                if (plan.provider != provider || plan.intra_op_threads != intra_op_threads ||
                    plan.inter_op_threads != 1 || plan.request_high_thread_qos != high_qos ||
                    plan.config_entries.size() != 1 ||
                    std::string_view(plan.config_entries.front().key) != "session.force_spinning_stop" ||
                    std::string_view(plan.config_entries.front().value) != "1") {
                    std::cerr << "Unexpected ONNX thread configuration for hardware concurrency "
                              << hardware_counts[index] << '\n';
                    return 1;
                }

                if (plan.disable_memory_pattern != directml || plan.sequential_execution != directml) {
                    std::cerr << "Unexpected ONNX execution flags\n";
                    return 1;
                }
                if (directml) {
                    const auto option = plan.provider_options.find("device_id");
                    if (!plan.provider_name || std::string_view(plan.provider_name) != "DML" ||
                        plan.provider_options.size() != 1 || option == plan.provider_options.end() ||
                        option->second != std::to_string(device_id)) {
                        std::cerr << "Unexpected DirectML provider options for device " << device_id << '\n';
                        return 1;
                    }
                } else if (plan.provider_name || !plan.provider_options.empty()) {
                    std::cerr << "Unexpected CPU provider options\n";
                    return 1;
                }

                for (const char* session : {"detector", "pose"}) {
                    const auto expected = std::string("ONNX session threading: session=") + session +
                                          (directml ? " provider=directml" : " provider=cpu") +
                                          " intra_op=" + std::to_string(intra_op_threads) +
                                          " inter_op=1 force_spinning_stop=1" + qos_suffix;
                    if (onnx_session_threading_message(session, plan) != expected) {
                        std::cerr << "Unexpected ONNX threading message for " << session << '\n';
                        return 1;
                    }
                }
            }
        }
    }

    const std::string directml_error =
        "ONNX Runtime DirectML initialization failed. The DirectML execution provider, DirectML.dll, or another "
        "DirectML runtime dependency may be missing, or the selected device may not support DirectML. Switch Detector "
        "Backend back to ONNX Runtime CPU or install a DirectML-enabled ONNX Runtime package. Detail: ";
    if (onnx_provider_initialization_error(cpu, "test detail") != "test detail" ||
        !onnx_provider_initialization_error(cpu, "").empty() ||
        onnx_provider_initialization_error(dml, "test detail") != directml_error + "test detail" ||
        onnx_provider_initialization_error(dml, "") != directml_error + "unknown error") {
        std::cerr << "Unexpected ONNX initialization error text\n";
        return 1;
    }

    return 0;
}
