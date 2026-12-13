#pragma once

#include "directml_device_selection.hpp"
#include "onnx_runtime_environment.hpp"

#include <onnxruntime_cxx_api.h>

#include <exception>

namespace autoframing {

struct DirectMlDeviceList {
    std::vector<DirectMlDeviceInfo> devices;
    std::string error;
};

inline DirectMlDeviceList list_directml_devices() {
    try {
        const auto env = acquire_onnx_runtime_environment();
        const auto value = [](Ort::ConstKeyValuePairs pairs, const char* key) -> std::string_view {
            const char* text = pairs ? pairs.GetValue(key) : nullptr;
            return text ? text : "";
        };
        const auto index = [](std::string_view text) {
            if (text.empty())
                return -1;
            int result = -1;
            const auto end = text.data() + text.size();
            const auto parsed = std::from_chars(text.data(), end, result);
            return parsed.ec == std::errc{} && parsed.ptr == end && result >= 0 ? result : -1;
        };

        DirectMlDeviceList list;
        for (const auto& ep : env->GetEpDevices()) {
            if (std::string_view(ep.EpName()) != "DmlExecutionProvider")
                continue;
            const auto hardware = ep.Device();
            if (!hardware || hardware.Type() != OrtHardwareDeviceType_GPU)
                continue;
            const auto metadata = hardware.Metadata();
            std::optional<bool> discrete;
            if (const auto text = value(metadata, "Discrete"); text == "1" || text == "0")
                discrete = text == "1";
            list.devices.push_back({
                std::string(value(metadata, "Description")),
                parse_directml_luid(value(metadata, "LUID")).value_or(0),
                index(value(metadata, "DxgiAdapterNumber")),
                index(value(metadata, "DxgiHighPerformanceIndex")),
                discrete,
                index(value(ep.EpOptions(), "device_id")),
            });
        }
        return list;
    } catch (const std::exception& error) {
        return {{}, error.what()};
    } catch (...) {
        return {{}, "unknown DirectML device query error"};
    }
}

} // namespace autoframing
