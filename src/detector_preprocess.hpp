#pragma once
#include "detector.hpp"
#include "letterbox.hpp"
#include <algorithm>
#include <cmath>
#include <vector>
namespace autoframing {
inline bool preprocess_rgba_to_chw(const Frame& frame, int input_width, int input_height, LetterboxInfo& info,
                                   bool center_letterbox, float value_scale,
                                   const WorkerCancellationCoordinator* cancellation, std::vector<float>& tensor) {
    info.input_width = input_width;
    info.input_height = input_height;
    info.scale = std::min(static_cast<float>(input_width) / static_cast<float>(frame.width),
                          static_cast<float>(input_height) / static_cast<float>(frame.height));
    info.resized_width = std::max(1, static_cast<int>(std::round(static_cast<float>(frame.width) * info.scale)));
    info.resized_height = std::max(1, static_cast<int>(std::round(static_cast<float>(frame.height) * info.scale)));
    info.pad_x = center_letterbox ? (static_cast<float>(input_width - info.resized_width) * 0.5f) : 0.0f;
    info.pad_y = center_letterbox ? (static_cast<float>(input_height - info.resized_height) * 0.5f) : 0.0f;

    const size_t plane = static_cast<size_t>(input_width) * input_height;
    tensor.assign(plane * 3, 114.0f * value_scale);
    const int pad_x = static_cast<int>(std::round(info.pad_x));
    const int pad_y = static_cast<int>(std::round(info.pad_y));
    struct Column {
        int x0;
        int x1;
        float wx;
    };
    std::vector<Column> columns(static_cast<size_t>(info.resized_width));
    for (int x = 0; x < info.resized_width; ++x) {
        const float src_x = (static_cast<float>(x) + 0.5f) / info.scale - 0.5f;
        const float clamped_x = std::clamp(src_x, 0.0f, static_cast<float>(frame.width - 1));
        const int x0 = static_cast<int>(std::floor(clamped_x));
        columns[x] = {x0, std::min<int>(x0 + 1, static_cast<int>(frame.width - 1)), clamped_x - static_cast<float>(x0)};
    }

    for (int y = 0; y < info.resized_height; ++y) {
        if (cancellation != nullptr && cancellation->stop_requested())
            return false;
        const int dst_y = pad_y + y;
        if (dst_y < 0 || dst_y >= input_height) {
            continue;
        }

        const float src_y = (static_cast<float>(y) + 0.5f) / info.scale - 0.5f;
        const float clamped_y = std::clamp(src_y, 0.0f, static_cast<float>(frame.height - 1));
        const int y0 = static_cast<int>(std::floor(clamped_y));
        const int y1 = std::min<int>(y0 + 1, static_cast<int>(frame.height - 1));
        const float wy = clamped_y - static_cast<float>(y0);
        const auto* row0 = frame.rgba.data() + static_cast<size_t>(y0) * frame.rgba_stride;
        const auto* row1 = frame.rgba.data() + static_cast<size_t>(y1) * frame.rgba_stride;
        for (int x = 0; x < info.resized_width; ++x) {
            const int dst_x = pad_x + x;
            if (dst_x < 0 || dst_x >= input_width) {
                continue;
            }

            const auto& column = columns[x];
            const float wx = column.wx;
            const auto* p00 = row0 + column.x0 * 4;
            const auto* p10 = row0 + column.x1 * 4;
            const auto* p01 = row1 + column.x0 * 4;
            const auto* p11 = row1 + column.x1 * 4;
            const size_t index = static_cast<size_t>(dst_y) * input_width + dst_x;
            for (int channel = 0; channel < 3; ++channel) {
                const float top =
                    static_cast<float>(p00[channel]) * (1.0f - wx) + static_cast<float>(p10[channel]) * wx;
                const float bottom =
                    static_cast<float>(p01[channel]) * (1.0f - wx) + static_cast<float>(p11[channel]) * wx;
                tensor[static_cast<size_t>(channel) * plane + index] = (top * (1.0f - wy) + bottom * wy) * value_scale;
            }
        }
    }

    return true;
}

} // namespace autoframing
