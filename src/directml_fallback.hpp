#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace autoframing {

enum class DirectMlFallbackAction { None, RebuildDirectMl, FallBackToCpu };
enum class DirectMlFallbackReason { None, InitializationFailed, RepeatedInferenceFailures };

class DirectMlFallbackPolicy {
  public:
    DirectMlFallbackAction on_start_failure() {
        if (on_cpu_)
            return DirectMlFallbackAction::None;
        on_cpu_ = true;
        return DirectMlFallbackAction::FallBackToCpu;
    }

    DirectMlFallbackAction on_inference(bool ok) {
        if (on_cpu_)
            return DirectMlFallbackAction::None;
        if (ok) {
            failures_ = 0;
            return DirectMlFallbackAction::None;
        }
        if (++failures_ < 3)
            return DirectMlFallbackAction::None;
        failures_ = 0;
        if (rebuilt_)
            return on_start_failure();
        rebuilt_ = true;
        return DirectMlFallbackAction::RebuildDirectMl;
    }

    DirectMlFallbackAction reset() {
        *this = {};
        return DirectMlFallbackAction::None;
    }

  private:
    unsigned int failures_ = 0;
    bool rebuilt_ = false;
    bool on_cpu_ = false;
};

class FailureLogLimiter {
  public:
    // A value allows a log entry and gives the number of intervening failures it suppressed.
    std::optional<uint64_t> on_failure(uint64_t monotonic_ns) {
        if (last_log_ns_ && monotonic_ns - *last_log_ns_ < interval_ns) {
            ++suppressed_;
            return std::nullopt;
        }
        const uint64_t suppressed = suppressed_;
        last_log_ns_ = monotonic_ns;
        suppressed_ = 0;
        return suppressed;
    }

  private:
    static constexpr uint64_t interval_ns = 10'000'000'000;
    std::optional<uint64_t> last_log_ns_;
    uint64_t suppressed_ = 0;
};

struct DirectMlLabFault {
    enum class Mode { None, Invalid, Init, Run };

    Mode mode = Mode::None;
    uint64_t first_call = 0;
    std::optional<uint64_t> call_count;

    static DirectMlLabFault parse(std::string_view value) {
        if (value == "init")
            return {Mode::Init, 0, {}};
        if (value.substr(0, 4) != "run:")
            return {Mode::Invalid, 0, {}};
        value.remove_prefix(4);
        const auto separator = value.find(':');
        const auto start = positive_integer(value.substr(0, separator));
        if (!start)
            return {Mode::Invalid, 0, {}};
        if (separator == std::string_view::npos)
            return {Mode::Run, *start, {}};
        const auto count = positive_integer(value.substr(separator + 1));
        if (!count)
            return {Mode::Invalid, 0, {}};
        return {Mode::Run, *start, count};
    }

    bool fails_start() const { return mode == Mode::Init; }

    bool fails_inference(uint64_t call) const {
        return mode == Mode::Run && call >= first_call && (!call_count || call - first_call < *call_count);
    }

  private:
    static std::optional<uint64_t> positive_integer(std::string_view value) {
        if (value.empty())
            return std::nullopt;
        uint64_t result = 0;
        const auto end = value.data() + value.size();
        const auto parsed = std::from_chars(value.data(), end, result);
        if (parsed.ec != std::errc{} || parsed.ptr != end || result == 0)
            return std::nullopt;
        return result;
    }
};

constexpr const char* directml_starting_status() { return "Starting"; }

constexpr const char* directml_starting_detail(bool rebuilding) {
    return rebuilding ? "Restarting ONNX Runtime DirectML after inference failures."
                      : "Starting ONNX Runtime DirectML.";
}

constexpr const char* directml_cpu_running_detail() {
    return "ONNX Runtime CPU detector is running (DirectML fallback).";
}

inline std::string directml_fallback_log(DirectMlFallbackReason trigger, DirectMlFallbackAction action,
                                         std::string_view error) {
    const char* failure =
        trigger == DirectMlFallbackReason::InitializationFailed ? "start failure" : "3 inference failures";
    const char* recovery = action == DirectMlFallbackAction::RebuildDirectMl ? "rebuild DirectML" : "use CPU";
    std::string message = "[obs-auto-framing] DirectML fallback: ";
    message += failure;
    message += " -> ";
    message += recovery;
    message += "; reason: ";
    message += error;
    return message;
}

constexpr const char* directml_rebuilt_log() { return "[obs-auto-framing] Rebuilt DirectML session is running."; }
constexpr const char* directml_lab_init_error() { return "lab fault: simulated DirectML initialization failure"; }
constexpr const char* directml_lab_run_error() { return "lab fault: simulated DirectML inference failure"; }

constexpr const char* directml_invalid_lab_fault_log() {
    return "[obs-auto-framing] Ignoring invalid OBS_AUTO_FRAMING_LAB_DIRECTML_FAULT.";
}

inline std::string onnx_inference_failure_log(std::string_view error, uint64_t suppressed) {
    std::string message = "[obs-auto-framing] ONNX inference failure: ";
    message += error;
    if (suppressed != 0)
        message += " (" + std::to_string(suppressed) + " suppressed)";
    return message;
}

} // namespace autoframing
