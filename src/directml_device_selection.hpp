#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace autoframing {

struct DirectMlDeviceInfo {
    std::string description;
    std::uint64_t luid = 0;
    int dxgi_adapter_number = -1;
    int high_performance_index = -1;
    std::optional<bool> discrete;
    int device_id = -1;
};

struct DirectMlDeviceRequest {
    std::optional<std::uint32_t> obs_adapter_index;
    std::optional<std::uint64_t> override_luid;
};

enum class DirectMlDeviceReason {
    ObsRenderAdapter,
    HighPerformanceGpu,
    LabOverride,
    DefaultDevice0,
};

struct DirectMlDeviceChoice {
    int device_id = 0;
    std::optional<DirectMlDeviceInfo> device;
    DirectMlDeviceReason reason = DirectMlDeviceReason::DefaultDevice0;
    std::string note;
};

inline std::optional<std::uint64_t> parse_directml_luid(std::string_view text) {
    if (text.empty() || text.size() > 20)
        return std::nullopt;
    std::uint64_t value = 0;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end)
        return std::nullopt;
    return value;
}

inline DirectMlDeviceChoice choose_directml_device(const std::vector<DirectMlDeviceInfo>& devices,
                                                   const DirectMlDeviceRequest& request) {
    std::string note;
    if (request.override_luid) {
        const auto device = std::find_if(devices.begin(), devices.end(), [&](const auto& candidate) {
            return candidate.device_id >= 0 && candidate.luid == *request.override_luid;
        });
        if (device != devices.end())
            return {device->device_id, *device, DirectMlDeviceReason::LabOverride, {}};
        note = "lab override LUID " + std::to_string(*request.override_luid) + " not found";
    }

    if (request.obs_adapter_index) {
        const auto device = std::find_if(devices.begin(), devices.end(), [&](const auto& candidate) {
            return candidate.device_id >= 0 && candidate.dxgi_adapter_number >= 0 &&
                   static_cast<std::uint32_t>(candidate.dxgi_adapter_number) == *request.obs_adapter_index;
        });
        if (device != devices.end()) {
            if (device->discrete == false) {
                const DirectMlDeviceInfo* preferred = nullptr;
                for (const auto& candidate : devices) {
                    if (candidate.discrete != true || candidate.device_id < 0)
                        continue;
                    if (!preferred || (candidate.high_performance_index >= 0 &&
                                       (preferred->high_performance_index < 0 ||
                                        candidate.high_performance_index < preferred->high_performance_index))) {
                        preferred = &candidate;
                    }
                }
                if (preferred) {
                    if (!note.empty())
                        note += "; ";
                    note += "OBS renders on " + device->description + " (integrated)";
                    return {preferred->device_id, *preferred, DirectMlDeviceReason::HighPerformanceGpu,
                            std::move(note)};
                }
            }
            return {device->device_id, *device, DirectMlDeviceReason::ObsRenderAdapter, std::move(note)};
        }
    }

    if (!note.empty())
        note += "; ";
    if (request.obs_adapter_index)
        note += "OBS render adapter index " + std::to_string(*request.obs_adapter_index) + " not found";
    else
        note += "OBS render adapter index unavailable";

    const auto device =
        std::find_if(devices.begin(), devices.end(), [](const auto& candidate) { return candidate.device_id == 0; });
    return {0, device == devices.end() ? std::nullopt : std::optional{*device}, DirectMlDeviceReason::DefaultDevice0,
            std::move(note)};
}

inline std::string_view directml_device_reason_text(DirectMlDeviceReason reason) {
    switch (reason) {
    case DirectMlDeviceReason::ObsRenderAdapter:
        return "OBS render GPU";
    case DirectMlDeviceReason::HighPerformanceGpu:
        return "high-performance GPU";
    case DirectMlDeviceReason::LabOverride:
        return "lab override";
    case DirectMlDeviceReason::DefaultDevice0:
        return "default device 0";
    }
    return "default device 0";
}

inline std::string directml_device_status_text(const DirectMlDeviceChoice& choice) {
    const std::string_view name =
        choice.device && !choice.device->description.empty() ? std::string_view(choice.device->description) : "unknown";
    return "GPU: " + std::string(name) + " (" + std::string(directml_device_reason_text(choice.reason)) + ")";
}

inline std::string directml_device_log_message(const DirectMlDeviceChoice& choice,
                                               const std::vector<DirectMlDeviceInfo>& devices) {
    std::string message = "DirectML GPU selection: device_id=" + std::to_string(choice.device_id) + "; " +
                          directml_device_status_text(choice);
    if (!choice.note.empty())
        message += "; note: " + choice.note;
    message += "; candidates=[";
    for (const auto& device : devices) {
        if (&device != &devices.front())
            message += ", ";
        const char* discrete = "unknown";
        if (device.discrete)
            discrete = *device.discrete ? "1" : "0";
        message += device.description + " (LUID=" + std::to_string(device.luid) +
                   ", DxgiAdapterNumber=" + std::to_string(device.dxgi_adapter_number) +
                   ", DxgiHighPerformanceIndex=" + std::to_string(device.high_performance_index) +
                   ", Discrete=" + discrete + ", device_id=" + std::to_string(device.device_id) + ")";
    }
    return message + "]";
}

} // namespace autoframing
