#pragma once

#include "detector.hpp"
#include "reacquisition.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>

namespace autoframing {

enum class DebugOverlayUpdate { None, Publish, Clear };

inline DebugOverlayUpdate debug_overlay_update(bool overlay_enabled, bool data_published) {
    if (overlay_enabled)
        return DebugOverlayUpdate::Publish;
    return data_published ? DebugOverlayUpdate::Clear : DebugOverlayUpdate::None;
}

inline bool rgba_buffer_size(uint32_t width, uint32_t height, uint32_t rgba_stride, size_t& size) {
    if (width == 0 || height == 0 || rgba_stride < width * 4ULL) {
        return false;
    }

    const uint64_t required_size = static_cast<uint64_t>(rgba_stride) * static_cast<uint64_t>(height);
    if (required_size > static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
        return false;
    }

    size = static_cast<size_t>(required_size);
    return true;
}

inline bool ensure_frame_rgba_buffer(Frame& frame, uint32_t width, uint32_t height, uint32_t rgba_stride,
                                     uint64_t timestamp_ns) {
    size_t required_size = 0;
    if (!rgba_buffer_size(width, height, rgba_stride, required_size)) {
        return false;
    }

    const bool layout_changed = frame.width != width || frame.height != height || frame.rgba_stride != rgba_stride;
    frame.width = width;
    frame.height = height;
    frame.timestamp_ns = timestamp_ns;
    frame.rgba_stride = rgba_stride;

    if (layout_changed || frame.rgba.size() != required_size) {
        frame.rgba.resize(required_size);
    }

    return true;
}

inline uint64_t detection_interval_ns(uint32_t detection_interval_ms) {
    return static_cast<uint64_t>(detection_interval_ms) * 1000000ULL;
}

inline bool detection_result_latency_ms(uint64_t consumed_monotonic_ns, uint64_t captured_monotonic_ns,
                                        double& latency_ms) {
    constexpr uint64_t max_plausible_latency_ns = 60ULL * 1000000000ULL;
    if (captured_monotonic_ns == 0 || consumed_monotonic_ns < captured_monotonic_ns) {
        return false;
    }

    const uint64_t elapsed_ns = consumed_monotonic_ns - captured_monotonic_ns;
    if (elapsed_ns > max_plausible_latency_ns) {
        return false;
    }

    latency_ms = static_cast<double>(elapsed_ns) / 1000000.0;
    return true;
}

inline bool detection_interval_elapsed(uint64_t now_ns, uint64_t last_submit_ns, uint32_t detection_interval_ms,
                                       uint64_t capture_lead_ns = 0) {
    if (last_submit_ns == 0 || now_ns < last_submit_ns) {
        return true;
    }

    const uint64_t interval_ns = detection_interval_ns(detection_interval_ms);
    const uint64_t elapsed_ns = now_ns - last_submit_ns;
    if (elapsed_ns >= interval_ns) {
        return true;
    }

    return capture_lead_ns > 0 && elapsed_ns + capture_lead_ns >= interval_ns;
}

// A frame captured before submission is due only goes stale; reacquisition bursts
// remain limited to the configured interval, as they are today.
inline uint32_t capture_gate_interval_ms(const ReacquisitionConfig& config, const ReacquisitionRuntime& runtime,
                                         double smoothed_inference_ms) {
    return std::max(config.normal_interval_ms, effective_detection_interval_ms(config, runtime, smoothed_inference_ms));
}

struct CaptureSchedulingState {
    bool auto_framing_enabled = true;
    bool onnx_backend = false;
    bool worker_enabled = false;
    bool worker_faulted = false;
    bool stop_worker = false;
    bool pending_frame_available = false;
    bool captured_frame_available = false;
    uint64_t now_ns = 0;
    uint64_t last_submit_ns = 0;
    uint32_t detection_interval_ms = 0;
    uint64_t capture_lead_ns = 0;
};

inline bool should_capture_detection_frame(const CaptureSchedulingState& state) {
    if (!state.auto_framing_enabled || !state.onnx_backend || !state.worker_enabled || state.worker_faulted ||
        state.stop_worker || state.pending_frame_available || state.captured_frame_available) {
        return false;
    }

    return detection_interval_elapsed(state.now_ns, state.last_submit_ns, state.detection_interval_ms,
                                      state.capture_lead_ns);
}

} // namespace autoframing
