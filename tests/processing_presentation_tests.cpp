#include "processing_presentation.hpp"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace autoframing;

namespace {

using Backend = DetectorBackend;
using Fallback = DirectMlFallbackReason;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void require_choice(const ProcessingChoice& choice, std::string_view value, std::string_view label, bool enabled) {
    require(choice.value == value, "Processing item stored value");
    require(choice.label == label, "Processing item label");
    require(choice.enabled == enabled, "Processing item enabled state");
}

void test_choices() {
    for (const bool private_lab : {false, true}) {
        for (const bool directml_available : {false, true}) {
            const auto choices = processing_choices(private_lab, directml_available);
            require(choices.size() == (private_lab ? 3u : 2u), "Only private-lab builds list Mock");
            require_choice(choices[0], "onnxruntime_cpu", "CPU", true);
            require_choice(choices[1], "onnxruntime_directml",
                           directml_available ? "GPU (experimental)" : "GPU (not available in this package)",
                           directml_available);
            if (private_lab)
                require_choice(choices[2], "mock", "Mock (lab test)", true);
        }
    }
}

void test_processing_line() {
    constexpr auto cpu = Backend::OnnxRuntimeCpu;
    constexpr auto gpu = Backend::OnnxRuntimeDirectMl;
    constexpr auto none = Fallback::None;
    constexpr auto start_failed = Fallback::InitializationFailed;
    constexpr auto run_failed = Fallback::RepeatedInferenceFailures;

    require(processing_line(cpu, none, true, {}) == "Processing: CPU", "CPU processing line");
    require(processing_line(gpu, none, true, "GPU: NVIDIA GeForce RTX 4070 Laptop GPU (OBS render GPU)") ==
                "Processing: GPU (experimental) - NVIDIA GeForce RTX 4070 Laptop GPU (OBS render GPU)",
            "GPU processing line with device description");
    require(processing_line(gpu, none, true, {}) == "Processing: GPU (experimental)", "GPU processing while starting");
    require(processing_line(gpu, none, true, "GPU: unknown (default device 0)") == "Processing: GPU (experimental)",
            "GPU processing without a known device");
    require(processing_line(gpu, start_failed, true, {}) == "Processing: CPU - the GPU could not start",
            "GPU start failure in a GPU package");
    require(processing_line(gpu, start_failed, false, {}) ==
                "Processing: CPU - GPU processing is not available in this package",
            "GPU start failure in a CPU package");
    require(processing_line(gpu, run_failed, true, {}) == "Processing: CPU - the GPU failed repeatedly",
            "Repeated GPU inference failures");
    require(processing_line(Backend::Mock, none, false, {}) == "Processing: Mock (lab test)", "Mock processing line");
}

void test_waiting_for_captured_frame_status() {
    constexpr uint64_t last_detection_ns = 1000000000;
    constexpr uint64_t half_second_ns = 500000000;
    constexpr double threshold_ms = stale_detection_age_threshold_ms(150);

    require(waiting_for_captured_frame_status_due(0, 0, last_detection_ns, threshold_ms),
            "Waiting status is due before any processed detection");
    require(!waiting_for_captured_frame_status_due(last_detection_ns, 0, last_detection_ns + half_second_ns - 1,
                                                   threshold_ms),
            "Keep the status while the latest detection is fresh");
    require(
        !waiting_for_captured_frame_status_due(last_detection_ns, 0, last_detection_ns + half_second_ns, threshold_ms),
        "Keep the status at the staleness threshold");
    require(waiting_for_captured_frame_status_due(last_detection_ns, 0, last_detection_ns + half_second_ns + 1,
                                                  threshold_ms),
            "Waiting status is due after the staleness threshold");
    require(!waiting_for_captured_frame_status_due(last_detection_ns, 0, last_detection_ns, threshold_ms),
            "Keep the status when the timestamps are equal");
    require(!waiting_for_captured_frame_status_due(last_detection_ns, 0, last_detection_ns - 1, threshold_ms),
            "Keep the status when the current timestamp precedes the detection");

    constexpr uint64_t now_ns = 2000000000;
    constexpr uint64_t one_ms_ns = 1000000;
    require(!waiting_for_captured_frame_status_due(last_detection_ns, now_ns - one_ms_ns, now_ns, threshold_ms),
            "A source frame 1 ms ago suppresses waiting while the detection is stale");
    require(!waiting_for_captured_frame_status_due(last_detection_ns, now_ns - half_second_ns, now_ns, threshold_ms),
            "A source frame at the staleness threshold suppresses waiting");
    require(waiting_for_captured_frame_status_due(last_detection_ns, now_ns - half_second_ns - 1, now_ns, threshold_ms),
            "Waiting is due when the detection and source frame are both past the staleness threshold");
    require(!waiting_for_captured_frame_status_due(last_detection_ns, now_ns + 1, now_ns, threshold_ms),
            "A source frame timestamp ahead of the tick suppresses waiting");
    require(!waiting_for_captured_frame_status_due(0, now_ns - one_ms_ns, now_ns, threshold_ms),
            "A recent source frame suppresses waiting before the first detection");
    require(!waiting_for_captured_frame_status_due(now_ns - one_ms_ns, 0, now_ns, threshold_ms),
            "A fresh detection suppresses waiting before any source frame was recorded");

    require(stale_detection_age_threshold_ms(80) == 500.0, "80 ms interval uses the 500 ms minimum");
    require(threshold_ms == 500.0, "150 ms interval uses the 500 ms minimum");
    require(stale_detection_age_threshold_ms(350) == 700.0, "350 ms interval doubles to 700 ms");
}

void test_status_details() {
    require(std::string_view(processing_running_detail(Backend::OnnxRuntimeCpu, Fallback::None)) ==
                "Detecting on the CPU.",
            "CPU running detail");
    require(std::string_view(processing_running_detail(Backend::OnnxRuntimeDirectMl, Fallback::None)) ==
                "Detecting on the GPU.",
            "GPU running detail");
    for (const auto reason : {Fallback::InitializationFailed, Fallback::RepeatedInferenceFailures})
        require(std::string_view(processing_running_detail(Backend::OnnxRuntimeDirectMl, reason)) ==
                    "Detecting on the CPU (GPU fallback).",
                "CPU fallback running detail");
    require(std::string_view(processing_starting_detail(false)) == "Starting GPU processing.", "GPU starting detail");
    require(std::string_view(processing_starting_detail(true)) == "Restarting GPU processing after errors.",
            "GPU restarting detail");
}

void test_provider_line() {
    require(std::string_view(processing_provider_line(Backend::OnnxRuntimeCpu, Fallback::None)) ==
                "ONNX Runtime provider: CPU",
            "CPU provider line");
    require(std::string_view(processing_provider_line(Backend::OnnxRuntimeDirectMl, Fallback::None)) ==
                "ONNX Runtime provider: DirectML",
            "DirectML provider line");
    for (const auto reason : {Fallback::InitializationFailed, Fallback::RepeatedInferenceFailures})
        require(std::string_view(processing_provider_line(Backend::OnnxRuntimeDirectMl, reason)) ==
                    "ONNX Runtime provider: CPU (DirectML fallback)",
                "CPU fallback provider line");
    require(std::string_view(processing_provider_line(Backend::Mock, Fallback::None)) ==
                "ONNX Runtime provider: none (mock)",
            "Mock provider line");
}

} // namespace

int main() {
    try {
        test_choices();
        test_processing_line();
        test_waiting_for_captured_frame_status();
        test_status_details();
        test_provider_line();
    } catch (const std::exception& error) {
        std::cerr << "processing_presentation_tests failed: " << error.what() << '\n';
        return 1;
    }

    std::cout << "processing_presentation_tests passed\n";
    return 0;
}
