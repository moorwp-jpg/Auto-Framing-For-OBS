#include "source_frame_layout.hpp"
#include "yuv.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace autoframing;

#if (defined(_M_X64) && !defined(_M_ARM64EC)) || defined(__x86_64__)
static_assert(source_frame_rgba_sse2_compiled, "x64 builds must compile SSE2 conversion");
#endif

namespace {

void check_i444_exhaustive() {
    std::array<uint8_t, 256> y{};
    std::array<uint8_t, 256> u{};
    std::array<uint8_t, 256> v{};
    for (size_t i = 0; i < y.size(); ++i) {
        y[i] = static_cast<uint8_t>(i);
    }

    SourceFrameLayout layout;
    layout.format = SourceFrameFormat::I444;
    layout.width = static_cast<uint32_t>(y.size());
    layout.height = 1;
    layout.data = {y.data(), u.data(), v.data()};
    layout.linesize = {y.size(), u.size(), v.size()};
    Frame frame;
    for (unsigned u_sample = 0; u_sample < 256; ++u_sample) {
        u.fill(static_cast<uint8_t>(u_sample));
        for (unsigned v_sample = 0; v_sample < 256; ++v_sample) {
            v.fill(static_cast<uint8_t>(v_sample));
            if (!copy_source_frame_layout_to_rgba(layout, frame) || frame.rgba.size() != 4 * y.size()) {
                throw std::runtime_error("exhaustive I444 row failed to convert");
            }
            for (size_t x = 0; x < y.size(); ++x) {
                std::array<uint8_t, 4> expected;
                yuv_to_rgba(y[x], u[x], v[x], expected.data());
                if (!std::equal(expected.begin(), expected.end(), frame.rgba.data() + x * 4)) {
                    throw std::runtime_error("I444 mismatch for Y=" + std::to_string(x) +
                                             ", U=" + std::to_string(u_sample) + ", V=" + std::to_string(v_sample));
                }
            }
        }
    }
}

void check_frame(SourceFrameFormat format, uint32_t width, uint32_t height, size_t padding, bool smooth,
                 uint32_t seed) {
    SourceFramePlaneRequirements requirements;
    if (!source_frame_plane_requirements(format, width, height, requirements)) {
        throw std::runtime_error("could not determine test plane requirements");
    }

    SourceFrameLayout layout;
    layout.format = format;
    layout.width = width;
    layout.height = height;
    layout.timestamp_ns = 12345;
    std::array<std::vector<uint8_t>, 4> planes;
    std::mt19937 random(seed);
    for (size_t plane = 0; plane < planes.size(); ++plane) {
        const size_t rows = requirements.row_count[plane];
        if (rows == 0) {
            continue;
        }
        const size_t stride = requirements.row_bytes[plane] + padding;
        auto& bytes = planes[plane];
        bytes.resize(stride * rows);
        layout.data[plane] = bytes.data();
        layout.linesize[plane] = stride;
        for (size_t y = 0; y < rows; ++y) {
            for (size_t x = 0; x < stride; ++x) {
                const size_t gradient = 16 + 100 * x / stride + 100 * y / rows + 9 * plane;
                bytes[y * stride + x] = static_cast<uint8_t>(smooth ? gradient + random() % 7 : random());
            }
        }
    }

    Frame converted;
    Frame reference;
    if (!copy_source_frame_layout_to_rgba(layout, converted) ||
        !copy_source_frame_layout_to_rgba_reference(layout, reference) || converted.rgba != reference.rgba ||
        converted.width != reference.width || converted.height != reference.height ||
        converted.rgba_stride != reference.rgba_stride || converted.timestamp_ns != reference.timestamp_ns) {
        throw std::runtime_error("conversion mismatch for format " + std::to_string(static_cast<int>(format)) + ", " +
                                 std::to_string(width) + "x" + std::to_string(height) + ", padding " +
                                 std::to_string(padding) + (smooth ? ", smooth" : ", random"));
    }
}

void check_all_formats() {
    constexpr std::array formats{
        SourceFrameFormat::Rgba, SourceFrameFormat::Bgra, SourceFrameFormat::Bgrx, SourceFrameFormat::Bgr3,
        SourceFrameFormat::Y800, SourceFrameFormat::Nv12, SourceFrameFormat::I420, SourceFrameFormat::I422,
        SourceFrameFormat::I444, SourceFrameFormat::Ayuv, SourceFrameFormat::I010, SourceFrameFormat::P010,
        SourceFrameFormat::Yuy2, SourceFrameFormat::Uyvy, SourceFrameFormat::Yvyu,
    };
    constexpr std::array sizes{
        std::pair{1u, 1u},  std::pair{7u, 5u},   std::pair{8u, 2u},  std::pair{9u, 3u},
        std::pair{15u, 7u}, std::pair{16u, 16u}, std::pair{17u, 9u}, std::pair{641u, 359u},
    };
    uint32_t seed = 794923;
    for (const auto format : formats) {
        for (const auto& [width, height] : sizes) {
            for (const size_t padding : {0u, 7u, 32u}) {
                for (const bool smooth : {false, true}) {
                    check_frame(format, width, height, padding, smooth, seed++);
                }
            }
        }
    }
    for (const auto format : {SourceFrameFormat::I420, SourceFrameFormat::Nv12, SourceFrameFormat::Yuy2}) {
        for (const bool smooth : {false, true}) {
            check_frame(format, 1921, 1081, 0, smooth, seed++);
        }
    }
}

} // namespace

int main() {
    try {
        check_i444_exhaustive();
        check_all_formats();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
