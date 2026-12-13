#include "source_frame_layout.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace autoframing;

namespace {

// Reuse all buffers; exclude three warmups and report 31 steady-state samples.
template <typename Operation> double median_ms(Operation operation) {
    std::vector<double> samples;
    for (int iteration = -3; iteration < 31; ++iteration) {
        const auto start = std::chrono::steady_clock::now();
        if (!operation()) {
            throw std::runtime_error("frame operation failed");
        }
        const double elapsed =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        if (iteration >= 0) {
            samples.push_back(elapsed);
        }
    }
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
}

} // namespace

int main() {
    try {
        struct FormatCase {
            const char* name;
            SourceFrameFormat format;
        };
        const std::array<FormatCase, 6> formats = {{{"I420", SourceFrameFormat::I420},
                                                    {"NV12", SourceFrameFormat::Nv12},
                                                    {"YUY2", SourceFrameFormat::Yuy2},
                                                    {"P010", SourceFrameFormat::P010},
                                                    {"BGRA", SourceFrameFormat::Bgra},
                                                    {"RGBA", SourceFrameFormat::Rgba}}};
        bool all_identical = true;
        std::cout << "format,snapshot_copy_ms,snapshot_convert_ms,direct_convert_ms,identical\n"
                  << std::fixed << std::setprecision(3);
        for (const auto& format : formats) {
            SourceFrameLayout layout;
            layout.format = format.format;
            layout.width = 1920;
            layout.height = 1080;
            layout.timestamp_ns = 123;
            SourceFramePlaneRequirements requirements;
            source_frame_plane_requirements(layout.format, layout.width, layout.height, requirements);
            std::array<std::vector<uint8_t>, 4> planes;
            for (size_t plane = 0; plane < planes.size(); ++plane) {
                if (requirements.row_count[plane] == 0) {
                    continue;
                }
                layout.linesize[plane] = requirements.row_bytes[plane] + 32;
                planes[plane].resize(layout.linesize[plane] * requirements.row_count[plane]);
                for (size_t y = 0; y < requirements.row_count[plane]; ++y) {
                    for (size_t x = 0; x < layout.linesize[plane]; ++x) {
                        planes[plane][y * layout.linesize[plane] + x] =
                            static_cast<uint8_t>((x * 13 + y * 29 + plane * 71) % 256);
                    }
                }
                layout.data[plane] = planes[plane].data();
            }
            SourceFrameSnapshot snapshot;
            Frame converted;
            Frame direct;
            const double copy_ms = median_ms([&] { return copy_source_frame_layout_to_snapshot(layout, snapshot); });
            const double convert_ms =
                median_ms([&] { return convert_source_frame_snapshot_to_rgba(snapshot, converted); });
            const double direct_ms = median_ms([&] { return copy_source_frame_layout_to_rgba(layout, direct); });
            const bool identical = converted.rgba == direct.rgba;
            all_identical = all_identical && identical;
            std::cout << format.name << ',' << copy_ms << ',' << convert_ms << ',' << direct_ms << ','
                      << (identical ? "true" : "false") << '\n';
        }
        return all_identical ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
