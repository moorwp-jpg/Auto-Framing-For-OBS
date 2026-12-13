#pragma once
#include "detector.hpp"
#include "letterbox.hpp"
#include <algorithm>
#include <cmath>
namespace autoframing::reference {
constexpr float letterbox_pad = 114.0f;
float sample_channel(const Frame& frame, float x, float y, int channel) {
    const float clamped_x = std::clamp(x, 0.0f, static_cast<float>(frame.width - 1));
    const float clamped_y = std::clamp(y, 0.0f, static_cast<float>(frame.height - 1));

    const int x0 = static_cast<int>(std::floor(clamped_x));
    const int y0 = static_cast<int>(std::floor(clamped_y));
    const int x1 = std::min<int>(x0 + 1, static_cast<int>(frame.width - 1));
    const int y1 = std::min<int>(y0 + 1, static_cast<int>(frame.height - 1));
    const float wx = clamped_x - static_cast<float>(x0);
    const float wy = clamped_y - static_cast<float>(y0);

    const auto pixel = [&frame, channel](int px, int py) -> float {
        const size_t offset = static_cast<size_t>(py) * frame.rgba_stride + static_cast<size_t>(px) * 4 + channel;
        return static_cast<float>(frame.rgba[offset]);
    };

    const float top = pixel(x0, y0) * (1.0f - wx) + pixel(x1, y0) * wx;
    const float bottom = pixel(x0, y1) * (1.0f - wx) + pixel(x1, y1) * wx;
    return top * (1.0f - wy) + bottom * wy;
}

std::vector<float> preprocess_rgba_to_chw(const Frame& frame, int input_width, int input_height, LetterboxInfo& info,
                                          bool center_letterbox, float value_scale,
                                          const WorkerCancellationCoordinator* cancellation) {
    info.input_width = input_width;
    info.input_height = input_height;
    info.scale = std::min(static_cast<float>(input_width) / static_cast<float>(frame.width),
                          static_cast<float>(input_height) / static_cast<float>(frame.height));
    info.resized_width = std::max(1, static_cast<int>(std::round(static_cast<float>(frame.width) * info.scale)));
    info.resized_height = std::max(1, static_cast<int>(std::round(static_cast<float>(frame.height) * info.scale)));
    info.pad_x = center_letterbox ? (static_cast<float>(input_width - info.resized_width) * 0.5f) : 0.0f;
    info.pad_y = center_letterbox ? (static_cast<float>(input_height - info.resized_height) * 0.5f) : 0.0f;

    const size_t plane = static_cast<size_t>(input_width) * input_height;
    std::vector<float> tensor(plane * 3, letterbox_pad * value_scale);

    for (int y = 0; y < info.resized_height; ++y) {
        if (cancellation != nullptr && cancellation->stop_requested())
            return {};
        const int dst_y = static_cast<int>(std::round(info.pad_y)) + y;
        if (dst_y < 0 || dst_y >= input_height) {
            continue;
        }

        const float src_y = (static_cast<float>(y) + 0.5f) / info.scale - 0.5f;
        for (int x = 0; x < info.resized_width; ++x) {
            const int dst_x = static_cast<int>(std::round(info.pad_x)) + x;
            if (dst_x < 0 || dst_x >= input_width) {
                continue;
            }

            const float src_x = (static_cast<float>(x) + 0.5f) / info.scale - 0.5f;
            const size_t index = static_cast<size_t>(dst_y) * input_width + dst_x;

            tensor[index] = sample_channel(frame, src_x, src_y, 0) * value_scale;
            tensor[plane + index] = sample_channel(frame, src_x, src_y, 1) * value_scale;
            tensor[plane * 2 + index] = sample_channel(frame, src_x, src_y, 2) * value_scale;
        }
    }

    return tensor;
}

} // namespace autoframing::reference
