#pragma once

#include "frame_pipeline.hpp"
#include "yuv_rgba_rows.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace autoframing {

enum class SourceFrameFormat {
    Rgba,
    Bgra,
    Bgrx,
    Bgr3,
    Y800,
    Nv12,
    I420,
    I422,
    I444,
    Ayuv,
    I010,
    P010,
    Yuy2,
    Uyvy,
    Yvyu,
    Unsupported,
};

struct SourceFrameLayout {
    SourceFrameFormat format = SourceFrameFormat::Unsupported;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t timestamp_ns = 0;
    std::array<const uint8_t*, 4> data{};
    std::array<size_t, 4> linesize{};
};

// Offsets keep owned planes valid across copy, move and swap.
struct SourceFrameSnapshot {
    SourceFrameFormat format = SourceFrameFormat::Unsupported;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t timestamp_ns = 0;
    uint64_t capture_monotonic_ns = 0;
    std::array<size_t, 4> row_bytes{};
    std::array<size_t, 4> byte_offsets{};
    std::vector<uint8_t> planes;

    bool has_planes() const { return !planes.empty(); }
};

enum class SourceFrameLayoutError {
    None,
    NullLayout,
    InvalidDimensions,
    UnsupportedFormat,
    MissingPlane,
    InsufficientLineSize,
    ArithmeticOverflow,
};

struct SourceFrameLayoutValidation {
    SourceFrameLayoutError error = SourceFrameLayoutError::None;
    size_t plane = 0;
    size_t actual_linesize = 0;
    size_t required_linesize = 0;

    bool valid() const { return error == SourceFrameLayoutError::None; }
};

struct SourceFramePlaneRequirements {
    std::array<size_t, 4> row_bytes{};
    std::array<size_t, 4> row_count{};
};

inline bool checked_size_multiply(size_t left, size_t right, size_t& result) {
    if (left != 0 && right > std::numeric_limits<size_t>::max() / left) {
        return false;
    }
    result = left * right;
    return true;
}

inline bool checked_ceiling_divide(size_t value, size_t divisor, size_t& result) {
    if (divisor == 0) {
        return false;
    }
    result = value / divisor + (value % divisor == 0 ? 0 : 1);
    return true;
}

inline bool source_frame_plane_requirements(SourceFrameFormat format, uint32_t width, uint32_t height,
                                            SourceFramePlaneRequirements& requirements) {
    requirements = {};
    if (width == 0 || height == 0) {
        return false;
    }

    const size_t source_width = width;
    const size_t source_height = height;
    size_t chroma_width = 0;
    size_t chroma_height = 0;
    if (!checked_ceiling_divide(source_width, 2, chroma_width) ||
        !checked_ceiling_divide(source_height, 2, chroma_height)) {
        return false;
    }

    const auto one_plane = [&](size_t row_bytes) {
        requirements.row_bytes[0] = row_bytes;
        requirements.row_count[0] = source_height;
        return true;
    };
    const auto planar_420 = [&](size_t luma_bytes, size_t chroma_bytes) {
        requirements.row_bytes = {luma_bytes, chroma_bytes, chroma_bytes, 0};
        requirements.row_count = {source_height, chroma_height, chroma_height, 0};
        return true;
    };
    const auto planar_422 = [&](size_t luma_bytes, size_t chroma_bytes) {
        requirements.row_bytes = {luma_bytes, chroma_bytes, chroma_bytes, 0};
        requirements.row_count = {source_height, source_height, source_height, 0};
        return true;
    };

    size_t row_bytes = 0;
    switch (format) {
    case SourceFrameFormat::Rgba:
    case SourceFrameFormat::Bgra:
    case SourceFrameFormat::Bgrx:
    case SourceFrameFormat::Ayuv:
        return checked_size_multiply(source_width, 4, row_bytes) && one_plane(row_bytes);
    case SourceFrameFormat::Bgr3:
        return checked_size_multiply(source_width, 3, row_bytes) && one_plane(row_bytes);
    case SourceFrameFormat::Y800:
        return one_plane(source_width);
    case SourceFrameFormat::Nv12:
        return checked_size_multiply(chroma_width, 2, row_bytes) &&
               (requirements.row_bytes = {source_width, row_bytes, 0, 0},
                requirements.row_count = {source_height, chroma_height, 0, 0}, true);
    case SourceFrameFormat::I420:
        return planar_420(source_width, chroma_width);
    case SourceFrameFormat::I422:
        return planar_422(source_width, chroma_width);
    case SourceFrameFormat::I444:
        requirements.row_bytes = {source_width, source_width, source_width, 0};
        requirements.row_count = {source_height, source_height, source_height, 0};
        return true;
    case SourceFrameFormat::I010:
        return checked_size_multiply(source_width, 2, row_bytes) &&
               checked_size_multiply(chroma_width, 2, requirements.row_bytes[1]) &&
               planar_420(row_bytes, requirements.row_bytes[1]);
    case SourceFrameFormat::P010:
        return checked_size_multiply(source_width, 2, row_bytes) &&
               checked_size_multiply(chroma_width, 4, requirements.row_bytes[1]) &&
               (requirements.row_bytes[0] = row_bytes, requirements.row_count[0] = source_height,
                requirements.row_count[1] = chroma_height, true);
    case SourceFrameFormat::Yuy2:
    case SourceFrameFormat::Uyvy:
    case SourceFrameFormat::Yvyu:
        return checked_size_multiply(source_width, 2, row_bytes) && one_plane(row_bytes);
    case SourceFrameFormat::Unsupported:
        return false;
    }
    return false;
}

inline SourceFrameLayoutValidation validate_source_frame_layout(const SourceFrameLayout& layout) {
    if (layout.width == 0 || layout.height == 0) {
        return {SourceFrameLayoutError::InvalidDimensions};
    }

    SourceFramePlaneRequirements requirements;
    if (!source_frame_plane_requirements(layout.format, layout.width, layout.height, requirements)) {
        return {layout.format == SourceFrameFormat::Unsupported ? SourceFrameLayoutError::UnsupportedFormat
                                                                : SourceFrameLayoutError::ArithmeticOverflow};
    }

    size_t destination_stride = 0;
    size_t destination_size = 0;
    if (!checked_size_multiply(layout.width, 4, destination_stride) ||
        destination_stride > std::numeric_limits<uint32_t>::max() ||
        !checked_size_multiply(destination_stride, layout.height, destination_size)) {
        return {SourceFrameLayoutError::ArithmeticOverflow};
    }

    for (size_t plane = 0; plane < requirements.row_count.size(); ++plane) {
        if (requirements.row_count[plane] == 0) {
            continue;
        }
        if (layout.data[plane] == nullptr) {
            return {SourceFrameLayoutError::MissingPlane, plane};
        }
        if (layout.linesize[plane] < requirements.row_bytes[plane]) {
            return {SourceFrameLayoutError::InsufficientLineSize, plane, layout.linesize[plane],
                    requirements.row_bytes[plane]};
        }

        size_t final_row_offset = 0;
        if (!checked_size_multiply(requirements.row_count[plane] - 1, layout.linesize[plane], final_row_offset) ||
            final_row_offset > std::numeric_limits<size_t>::max() - requirements.row_bytes[plane]) {
            return {SourceFrameLayoutError::ArithmeticOverflow, plane};
        }
    }

    return {};
}

inline SourceFrameLayoutValidation validate_source_frame_layout(const SourceFrameLayout* layout) {
    return layout == nullptr ? SourceFrameLayoutValidation{SourceFrameLayoutError::NullLayout}
                             : validate_source_frame_layout(*layout);
}

inline bool copy_source_frame_layout_to_snapshot(const SourceFrameLayout& layout, SourceFrameSnapshot& snapshot,
                                                 SourceFrameLayoutValidation* validation = nullptr) {
    const SourceFrameLayoutValidation result = validate_source_frame_layout(layout);
    if (validation != nullptr) {
        *validation = result;
    }
    if (!result.valid()) {
        return false;
    }

    SourceFramePlaneRequirements requirements;
    source_frame_plane_requirements(layout.format, layout.width, layout.height, requirements);
    std::array<size_t, 4> offsets{};
    size_t total_size = 0;
    for (size_t plane = 0; plane < offsets.size(); ++plane) {
        size_t plane_size = 0;
        if (!checked_size_multiply(requirements.row_bytes[plane], requirements.row_count[plane], plane_size) ||
            plane_size > std::numeric_limits<size_t>::max() - total_size) {
            if (validation != nullptr) {
                *validation = {SourceFrameLayoutError::ArithmeticOverflow, plane};
            }
            return false;
        }
        offsets[plane] = total_size;
        total_size += plane_size;
    }

    snapshot.planes.resize(total_size);
    for (size_t plane = 0; plane < offsets.size(); ++plane) {
        for (size_t row = 0; row < requirements.row_count[plane]; ++row) {
            std::memcpy(snapshot.planes.data() + offsets[plane] + row * requirements.row_bytes[plane],
                        layout.data[plane] + row * layout.linesize[plane], requirements.row_bytes[plane]);
        }
    }
    snapshot.format = layout.format;
    snapshot.width = layout.width;
    snapshot.height = layout.height;
    snapshot.timestamp_ns = layout.timestamp_ns;
    snapshot.capture_monotonic_ns = 0;
    snapshot.row_bytes = requirements.row_bytes;
    snapshot.byte_offsets = offsets;
    return true;
}

inline SourceFrameSnapshot source_frame_snapshot_without_planes(uint32_t width, uint32_t height, uint64_t timestamp_ns,
                                                                uint64_t capture_monotonic_ns) {
    SourceFrameSnapshot snapshot;
    snapshot.width = width;
    snapshot.height = height;
    snapshot.timestamp_ns = timestamp_ns;
    snapshot.capture_monotonic_ns = capture_monotonic_ns;
    return snapshot;
}

inline const uint8_t* source_frame_row(const SourceFrameLayout& layout, size_t plane, size_t row) {
    return layout.data[plane] + row * layout.linesize[plane];
}

namespace detail {

template <bool UseSse2>
inline bool copy_source_frame_layout_to_rgba_impl(const SourceFrameLayout& layout, Frame& frame,
                                                  SourceFrameLayoutValidation* validation = nullptr) {
    const SourceFrameLayoutValidation result = validate_source_frame_layout(layout);
    if (validation != nullptr) {
        *validation = result;
    }
    if (!result.valid()) {
        return false;
    }

    const uint32_t rgba_stride = static_cast<uint32_t>(static_cast<size_t>(layout.width) * 4);
    if (!ensure_frame_rgba_buffer(frame, layout.width, layout.height, rgba_stride, layout.timestamp_ns)) {
        if (validation != nullptr) {
            *validation = {SourceFrameLayoutError::ArithmeticOverflow};
        }
        return false;
    }

    for (uint32_t y = 0; y < layout.height; ++y) {
        uint8_t* const dst = frame.rgba.data() + static_cast<size_t>(y) * frame.rgba_stride;
        switch (layout.format) {
        case SourceFrameFormat::Rgba:
            std::memcpy(dst, source_frame_row(layout, 0, y), frame.rgba_stride);
            break;
        case SourceFrameFormat::Bgra:
        case SourceFrameFormat::Bgrx: {
            const uint8_t* const src = source_frame_row(layout, 0, y);
            for (uint32_t x = 0; x < layout.width; ++x) {
                const size_t offset = static_cast<size_t>(x) * 4;
                dst[offset] = src[offset + 2];
                dst[offset + 1] = src[offset + 1];
                dst[offset + 2] = src[offset];
                dst[offset + 3] = 255;
            }
            break;
        }
        case SourceFrameFormat::Bgr3: {
            const uint8_t* const src = source_frame_row(layout, 0, y);
            for (uint32_t x = 0; x < layout.width; ++x) {
                const size_t source_offset = static_cast<size_t>(x) * 3;
                const size_t destination_offset = static_cast<size_t>(x) * 4;
                dst[destination_offset] = src[source_offset + 2];
                dst[destination_offset + 1] = src[source_offset + 1];
                dst[destination_offset + 2] = src[source_offset];
                dst[destination_offset + 3] = 255;
            }
            break;
        }
        case SourceFrameFormat::Y800: {
            const uint8_t* const src = source_frame_row(layout, 0, y);
            for (uint32_t x = 0; x < layout.width; ++x) {
                const size_t offset = static_cast<size_t>(x) * 4;
                dst[offset] = src[x];
                dst[offset + 1] = src[x];
                dst[offset + 2] = src[x];
                dst[offset + 3] = 255;
            }
            break;
        }
        case SourceFrameFormat::Nv12: {
            const uint8_t* const y_plane = source_frame_row(layout, 0, y);
            const uint8_t* const uv_plane = source_frame_row(layout, 1, y / 2);
            yuv_rgba_rows::nv12<UseSse2>(y_plane, uv_plane, layout.width, dst);
            break;
        }
        case SourceFrameFormat::I420:
        case SourceFrameFormat::I422:
        case SourceFrameFormat::I444: {
            const size_t chroma_y = layout.format == SourceFrameFormat::I420 ? y / 2 : y;
            const uint8_t* const y_plane = source_frame_row(layout, 0, y);
            const uint8_t* const u_plane = source_frame_row(layout, 1, chroma_y);
            const uint8_t* const v_plane = source_frame_row(layout, 2, chroma_y);
            yuv_rgba_rows::planar<UseSse2>(y_plane, u_plane, v_plane, layout.format == SourceFrameFormat::I444,
                                           layout.width, dst);
            break;
        }
        case SourceFrameFormat::Ayuv: {
            const uint8_t* const src = source_frame_row(layout, 0, y);
            for (uint32_t x = 0; x < layout.width; ++x) {
                const size_t offset = static_cast<size_t>(x) * 4;
                const AyuvPixel pixel = unpack_ayuv_pixel(src + offset);
                yuv_to_rgba(pixel.y, pixel.u, pixel.v, dst + offset);
                dst[offset + 3] = pixel.a;
            }
            break;
        }
        case SourceFrameFormat::I010: {
            const uint8_t* const y_plane = source_frame_row(layout, 0, y);
            const uint8_t* const u_plane = source_frame_row(layout, 1, y / 2);
            const uint8_t* const v_plane = source_frame_row(layout, 2, y / 2);
            for (uint32_t x = 0; x < layout.width; ++x) {
                const size_t chroma_offset = static_cast<size_t>(x / 2) * 2;
                const uint8_t y8 = i010_sample_to_u8(read_le16(y_plane + static_cast<size_t>(x) * 2));
                const uint8_t u8 = i010_sample_to_u8(read_le16(u_plane + chroma_offset));
                const uint8_t v8 = i010_sample_to_u8(read_le16(v_plane + chroma_offset));
                yuv_to_rgba(y8, u8, v8, dst + static_cast<size_t>(x) * 4);
            }
            break;
        }
        case SourceFrameFormat::P010: {
            const uint8_t* const y_plane = source_frame_row(layout, 0, y);
            const uint8_t* const uv_plane = source_frame_row(layout, 1, y / 2);
            for (uint32_t x = 0; x < layout.width; ++x) {
                const size_t chroma_offset = static_cast<size_t>(x / 2) * 4;
                const uint8_t y8 = p010_sample_to_u8(read_le16(y_plane + static_cast<size_t>(x) * 2));
                const uint8_t u8 = p010_sample_to_u8(read_le16(uv_plane + chroma_offset));
                const uint8_t v8 = p010_sample_to_u8(read_le16(uv_plane + chroma_offset + 2));
                yuv_to_rgba(y8, u8, v8, dst + static_cast<size_t>(x) * 4);
            }
            break;
        }
        case SourceFrameFormat::Yuy2:
        case SourceFrameFormat::Uyvy:
        case SourceFrameFormat::Yvyu: {
            const uint8_t* const src = source_frame_row(layout, 0, y);
            const PackedYuvFormat format = layout.format == SourceFrameFormat::Yuy2   ? PackedYuvFormat::Yuy2
                                           : layout.format == SourceFrameFormat::Uyvy ? PackedYuvFormat::Uyvy
                                                                                      : PackedYuvFormat::Yvyu;
            yuv_rgba_rows::packed<UseSse2>(src, format, layout.width, dst);
            break;
        }
        case SourceFrameFormat::Unsupported:
            return false;
        }
    }

    return true;
}

} // namespace detail

inline bool copy_source_frame_layout_to_rgba_reference(const SourceFrameLayout& layout, Frame& frame,
                                                       SourceFrameLayoutValidation* validation = nullptr) {
    return detail::copy_source_frame_layout_to_rgba_impl<false>(layout, frame, validation);
}

inline bool copy_source_frame_layout_to_rgba(const SourceFrameLayout& layout, Frame& frame,
                                             SourceFrameLayoutValidation* validation = nullptr) {
    return detail::copy_source_frame_layout_to_rgba_impl<source_frame_rgba_sse2_compiled>(layout, frame, validation);
}

inline bool convert_source_frame_snapshot_to_rgba(const SourceFrameSnapshot& snapshot, Frame& frame) {
    if (!snapshot.has_planes()) {
        frame.width = snapshot.width;
        frame.height = snapshot.height;
        frame.timestamp_ns = snapshot.timestamp_ns;
        frame.capture_monotonic_ns = snapshot.capture_monotonic_ns;
        frame.rgba.clear();
        frame.rgba_stride = 0;
        return true;
    }

    SourceFrameLayout layout;
    layout.format = snapshot.format;
    layout.width = snapshot.width;
    layout.height = snapshot.height;
    layout.timestamp_ns = snapshot.timestamp_ns;
    layout.linesize = snapshot.row_bytes;
    SourceFramePlaneRequirements requirements;
    if (!source_frame_plane_requirements(layout.format, layout.width, layout.height, requirements)) {
        return false;
    }
    for (size_t plane = 0; plane < layout.data.size(); ++plane) {
        if (requirements.row_count[plane] == 0) {
            continue;
        }
        size_t plane_size = 0;
        if (!checked_size_multiply(snapshot.row_bytes[plane], requirements.row_count[plane], plane_size) ||
            snapshot.byte_offsets[plane] > snapshot.planes.size() ||
            plane_size > snapshot.planes.size() - snapshot.byte_offsets[plane]) {
            return false;
        }
        layout.data[plane] = snapshot.planes.data() + snapshot.byte_offsets[plane];
    }
    if (!copy_source_frame_layout_to_rgba(layout, frame)) {
        return false;
    }
    frame.capture_monotonic_ns = snapshot.capture_monotonic_ns;
    return true;
}

} // namespace autoframing
