#include "directml_fallback.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>

using namespace autoframing;

namespace {

using Action = DirectMlFallbackAction;
using Reason = DirectMlFallbackReason;
using Mode = DirectMlLabFault::Mode;

void require(bool condition, const char* context) {
    if (!condition) {
        std::cerr << context << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void expect_three_failures(DirectMlFallbackPolicy& policy, Action expected) {
    require(policy.on_inference(false) == Action::None, "First failure is below the threshold");
    require(policy.on_inference(false) == Action::None, "Second failure is below the threshold");
    require(policy.on_inference(false) == expected, "Third failure must trigger the expected action");
}

void test_policy() {
    DirectMlFallbackPolicy policy;
    require(policy.on_start_failure() == Action::FallBackToCpu, "Start failure falls back to CPU");
    require(policy.on_start_failure() == Action::None, "CPU does not handle a second start failure");
    for (int i = 0; i < 6; ++i)
        require(policy.on_inference(false) == Action::None, "CPU failures do not trigger actions");
    require(policy.on_inference(true) == Action::None, "CPU success does not trigger an action");

    require(policy.reset() == Action::None, "Reset does not trigger an action");
    require(policy.on_inference(false) == Action::None && policy.on_inference(false) == Action::None,
            "Two failures do not trigger an action");
    require(policy.on_inference(true) == Action::None, "Success clears the consecutive failure count");
    expect_three_failures(policy, Action::RebuildDirectMl);
    expect_three_failures(policy, Action::FallBackToCpu);

    policy.reset();
    expect_three_failures(policy, Action::RebuildDirectMl);
    require(policy.on_inference(true) == Action::None && policy.on_inference(true) == Action::None,
            "Successful inferences after a rebuild do not act");
    expect_three_failures(policy, Action::FallBackToCpu);

    policy.reset();
    expect_three_failures(policy, Action::RebuildDirectMl);
    require(policy.on_start_failure() == Action::FallBackToCpu, "Failed rebuild start falls back to CPU");
}

void test_limiter() {
    FailureLogLimiter limiter;
    require(limiter.on_failure(0) == 0, "First failure logs even at time zero");
    require(!limiter.on_failure(1), "Second failure is suppressed");
    require(!limiter.on_failure(9'999'999'999), "A failure before ten seconds is suppressed");
    require(limiter.on_failure(10'000'000'000) == 2, "Ten-second boundary reports both suppressed failures");
    require(!limiter.on_failure(19'999'999'999), "Limiter measures from the last log");
    require(limiter.on_failure(20'000'000'000) == 1, "Suppressed count restarts after logging");
    require(limiter.on_failure(50'000'000'000) == 0, "A long gap without failures reports zero suppressed");
}

void test_faults() {
    const DirectMlLabFault absent;
    require(absent.mode == Mode::None && !absent.fails_start() && !absent.fails_inference(60),
            "Absent variable leaves fault injection off");
    for (const auto value : {"", "run", "run:0", "run:a", "run:5:0", "inits", "run:", "run:1:", "run:1:2:3", "run:+1",
                             "run:-1", "run: 1", "run:1 ", "run:18446744073709551616"}) {
        const auto fault = DirectMlLabFault::parse(value);
        require(fault.mode == Mode::Invalid && !fault.fails_start() && !fault.fails_inference(60), value);
    }
    const auto init = DirectMlLabFault::parse("init");
    require(init.mode == Mode::Init && init.fails_start() && !init.fails_inference(60),
            "Init fault only affects starts");
    const auto persistent = DirectMlLabFault::parse("run:60");
    require(persistent.mode == Mode::Run && !persistent.fails_start() && !persistent.fails_inference(59) &&
                persistent.fails_inference(60) && persistent.fails_inference(600),
            "Persistent run fault starts at call 60");
    const auto finite = DirectMlLabFault::parse("run:60:3");
    require(finite.mode == Mode::Run && !finite.fails_start() && !finite.fails_inference(59) &&
                finite.fails_inference(60) && finite.fails_inference(61) && finite.fails_inference(62) &&
                !finite.fails_inference(63),
            "Finite run fault covers calls 60 through 62");
    const auto large = DirectMlLabFault::parse("run:18446744073709551615:2");
    require(large.fails_inference(std::numeric_limits<uint64_t>::max()), "Fault range arithmetic avoids overflow");
}

void test_text() {
    require(std::string_view(directml_starting_status()) == "Starting", "Starting status text");
    require(std::string_view(directml_starting_detail(false)) == "Starting ONNX Runtime DirectML.", "Startup detail");
    require(std::string_view(directml_starting_detail(true)) ==
                "Restarting ONNX Runtime DirectML after inference failures.",
            "Rebuild detail");
    require(std::string_view(directml_cpu_running_detail()) ==
                "ONNX Runtime CPU detector is running (DirectML fallback).",
            "CPU fallback detail");
    require(directml_fallback_log(Reason::InitializationFailed, Action::FallBackToCpu, "details") ==
                "[obs-auto-framing] DirectML fallback: start failure -> use CPU; reason: details",
            "Start failure log");
    require(directml_fallback_log(Reason::RepeatedInferenceFailures, Action::RebuildDirectMl, "details") ==
                "[obs-auto-framing] DirectML fallback: 3 inference failures -> rebuild DirectML; reason: details",
            "Rebuild log");
    require(directml_fallback_log(Reason::RepeatedInferenceFailures, Action::FallBackToCpu, "details") ==
                "[obs-auto-framing] DirectML fallback: 3 inference failures -> use CPU; reason: details",
            "Runtime fallback log");
    require(std::string_view(directml_rebuilt_log()) == "[obs-auto-framing] Rebuilt DirectML session is running.",
            "Rebuilt session log");
    require(std::string_view(directml_lab_init_error()) == "lab fault: simulated DirectML initialization failure",
            "Simulated initialization error");
    require(std::string_view(directml_lab_run_error()) == "lab fault: simulated DirectML inference failure",
            "Simulated inference error");
    require(std::string_view(directml_invalid_lab_fault_log()) ==
                "[obs-auto-framing] Ignoring invalid OBS_AUTO_FRAMING_LAB_DIRECTML_FAULT.",
            "Invalid fault warning");
    require(onnx_inference_failure_log("details", 0) == "[obs-auto-framing] ONNX inference failure: details",
            "First inference failure log");
    require(onnx_inference_failure_log("details", 2) ==
                "[obs-auto-framing] ONNX inference failure: details (2 suppressed)",
            "Rate-limited inference failure log");
}

} // namespace

int main() {
    test_policy();
    test_limiter();
    test_faults();
    test_text();
}
