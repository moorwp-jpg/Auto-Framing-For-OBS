#include "frame_pipeline.hpp"
#include "source_frame_layout.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace autoframing;

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void debug_overlay_publication_follows_feature_state() {
    require(debug_overlay_update(false, false) == DebugOverlayUpdate::None,
            "disabled overlay with no data does no work");
    require(debug_overlay_update(false, true) == DebugOverlayUpdate::Clear, "disabled overlay clears published data");
    require(debug_overlay_update(true, false) == DebugOverlayUpdate::Publish, "enabled overlay publishes initial data");
    require(debug_overlay_update(true, true) == DebugOverlayUpdate::Publish,
            "enabled overlay refreshes published data");
}

void frame_buffer_reuse_preserves_size_stride_and_storage() {
    Frame frame;
    require(ensure_frame_rgba_buffer(frame, 4, 3, 16, 10), "initial RGBA buffer allocation succeeds");
    require(frame.width == 4, "width is recorded");
    require(frame.height == 3, "height is recorded");
    require(frame.rgba_stride == 16, "stride is recorded");
    require(frame.rgba.size() == 48, "buffer size matches stride times height");

    uint8_t* const original_data = frame.rgba.data();
    frame.rgba[0] = 77;

    require(ensure_frame_rgba_buffer(frame, 4, 3, 16, 20), "same RGBA layout is accepted");
    require(frame.timestamp_ns == 20, "timestamp updates without changing layout");
    require(frame.rgba.size() == 48, "same layout preserves buffer size");
    require(frame.rgba_stride == 16, "same layout preserves stride");
    require(frame.rgba.data() == original_data, "same layout reuses existing storage");
    require(frame.rgba[0] == 77, "same layout does not clear existing pixels");
}

void frame_buffer_resize_tracks_layout_changes() {
    Frame frame;
    require(ensure_frame_rgba_buffer(frame, 4, 3, 16, 10), "initial RGBA buffer allocation succeeds");
    require(ensure_frame_rgba_buffer(frame, 5, 3, 20, 20), "changed RGBA layout is accepted");
    require(frame.width == 5, "changed width is recorded");
    require(frame.height == 3, "changed height is recorded");
    require(frame.rgba_stride == 20, "changed stride is recorded");
    require(frame.rgba.size() == 60, "changed layout resizes buffer");
}

struct OwnedSourceFrame {
    SourceFrameLayout layout;
    std::array<std::vector<uint8_t>, 4> storage;

    OwnedSourceFrame(SourceFrameFormat format, uint32_t width, uint32_t height, size_t padding = 0) {
        layout.format = format;
        layout.width = width;
        layout.height = height;
        layout.timestamp_ns = 99;

        SourceFramePlaneRequirements requirements;
        require(source_frame_plane_requirements(format, width, height, requirements),
                "test layout has supported requirements");
        for (size_t plane = 0; plane < storage.size(); ++plane) {
            if (requirements.row_count[plane] == 0) {
                continue;
            }
            layout.linesize[plane] = requirements.row_bytes[plane] + padding;
            storage[plane].resize(layout.linesize[plane] * requirements.row_count[plane] + 8, 0xA5);
            for (size_t index = 0; index < layout.linesize[plane] * requirements.row_count[plane]; ++index) {
                storage[plane][index] = static_cast<uint8_t>(32 + (index + plane * 17) % 160);
            }
            layout.data[plane] = storage[plane].data();
        }
    }
};

struct GoldenSourceFrame {
    static constexpr size_t guard_bytes = 8;
    SourceFrameLayout layout;
    SourceFramePlaneRequirements requirements;
    std::array<std::vector<uint8_t>, 4> storage;
    std::array<std::vector<uint8_t>, 4> before;

    GoldenSourceFrame(SourceFrameFormat format, size_t padding) {
        layout.format = format;
        layout.width = 3;
        layout.height = 3;
        layout.timestamp_ns = 99;
        require(source_frame_plane_requirements(format, layout.width, layout.height, requirements),
                "golden fixture has supported requirements");
        for (size_t plane = 0; plane < storage.size(); ++plane) {
            if (requirements.row_count[plane] == 0) {
                continue;
            }
            layout.linesize[plane] = requirements.row_bytes[plane] + padding;
            storage[plane].assign(guard_bytes + layout.linesize[plane] * requirements.row_count[plane] + guard_bytes,
                                  0xD7);
            layout.data[plane] = storage[plane].data() + guard_bytes;
        }
        populate_active_bytes();
        before = storage;
    }

    uint8_t* row(size_t plane, size_t row_index) {
        return const_cast<uint8_t*>(layout.data[plane]) + row_index * layout.linesize[plane];
    }

    void write_le16(size_t plane, size_t row_index, size_t offset, uint16_t value) {
        uint8_t* const destination = row(plane, row_index) + offset;
        destination[0] = static_cast<uint8_t>(value & 0xFFU);
        destination[1] = static_cast<uint8_t>(value >> 8U);
    }

    void populate_active_bytes() {
        const auto luma = [](size_t y, size_t x) { return static_cast<uint8_t>(70 + y * 30 + x * 7); };
        const auto chroma_u = [](size_t y, size_t x) { return static_cast<uint8_t>(90 + y * 20 + x * 11); };
        const auto chroma_v = [](size_t y, size_t x) { return static_cast<uint8_t>(170 + y * 15 + x * 9); };
        switch (layout.format) {
        case SourceFrameFormat::Rgba:
        case SourceFrameFormat::Bgra:
        case SourceFrameFormat::Bgrx:
        case SourceFrameFormat::Bgr3: {
            const size_t bytes_per_pixel = layout.format == SourceFrameFormat::Bgr3 ? 3 : 4;
            for (size_t y = 0; y < 3; ++y) {
                for (size_t x = 0; x < 3; ++x) {
                    for (size_t byte = 0; byte < bytes_per_pixel; ++byte) {
                        row(0, y)[x * bytes_per_pixel + byte] = static_cast<uint8_t>(30 + y * 40 + x * 9 + byte * 3);
                    }
                }
            }
            break;
        }
        case SourceFrameFormat::Y800:
            for (size_t y = 0; y < 3; ++y)
                for (size_t x = 0; x < 3; ++x)
                    row(0, y)[x] = luma(y, x);
            break;
        case SourceFrameFormat::Nv12:
            for (size_t y = 0; y < 3; ++y)
                for (size_t x = 0; x < 3; ++x)
                    row(0, y)[x] = luma(y, x);
            for (size_t y = 0; y < 2; ++y)
                for (size_t x = 0; x < 2; ++x) {
                    row(1, y)[x * 2] = chroma_u(y, x);
                    row(1, y)[x * 2 + 1] = chroma_v(y, x);
                }
            break;
        case SourceFrameFormat::I420:
        case SourceFrameFormat::I422:
        case SourceFrameFormat::I444: {
            const size_t chroma_width = layout.format == SourceFrameFormat::I444 ? 3 : 2;
            const size_t chroma_height = layout.format == SourceFrameFormat::I420 ? 2 : 3;
            for (size_t y = 0; y < 3; ++y)
                for (size_t x = 0; x < 3; ++x)
                    row(0, y)[x] = luma(y, x);
            for (size_t y = 0; y < chroma_height; ++y)
                for (size_t x = 0; x < chroma_width; ++x) {
                    row(1, y)[x] = chroma_u(y, x);
                    row(2, y)[x] = chroma_v(y, x);
                }
            break;
        }
        case SourceFrameFormat::Ayuv:
            for (size_t y = 0; y < 3; ++y)
                for (size_t x = 0; x < 3; ++x) {
                    uint8_t* const pixel = row(0, y) + x * 4;
                    pixel[0] = static_cast<uint8_t>(180 + y * 10 + x * 4);
                    pixel[1] = static_cast<uint8_t>(90 + y * 7 + x * 5);
                    pixel[2] = static_cast<uint8_t>(70 + y * 20 + x * 6);
                    pixel[3] = static_cast<uint8_t>(110 + y * 13 + x * 3);
                }
            break;
        case SourceFrameFormat::I010:
        case SourceFrameFormat::P010: {
            const bool p010 = layout.format == SourceFrameFormat::P010;
            const auto encode = [p010](uint16_t value) { return static_cast<uint16_t>(p010 ? value << 6U : value); };
            for (size_t y = 0; y < 3; ++y)
                for (size_t x = 0; x < 3; ++x)
                    write_le16(0, y, x * 2, encode(static_cast<uint16_t>(200 + y * 100 + x * 17)));
            for (size_t y = 0; y < 2; ++y)
                for (size_t x = 0; x < 2; ++x) {
                    const uint16_t u = encode(static_cast<uint16_t>(300 + y * 70 + x * 17));
                    const uint16_t v = encode(static_cast<uint16_t>(600 + y * 50 + x * 13));
                    if (p010) {
                        write_le16(1, y, x * 4, u);
                        write_le16(1, y, x * 4 + 2, v);
                    } else {
                        write_le16(1, y, x * 2, u);
                        write_le16(2, y, x * 2, v);
                    }
                }
            break;
        }
        case SourceFrameFormat::Yuy2:
        case SourceFrameFormat::Uyvy:
        case SourceFrameFormat::Yvyu:
            for (size_t y = 0; y < 3; ++y) {
                for (size_t x = 0; x < 3; x += 2) {
                    const uint8_t y0 = static_cast<uint8_t>(70 + y * 30 + x * 8);
                    const uint8_t u = static_cast<uint8_t>(90 + y * 13 + x * 5);
                    const uint8_t y1 = static_cast<uint8_t>(80 + y * 30 + x * 8);
                    const uint8_t v = static_cast<uint8_t>(175 + y * 9 + x * 4);
                    uint8_t* const group = row(0, y) + x * 2;
                    if (layout.format == SourceFrameFormat::Yuy2) {
                        group[0] = y0;
                        group[1] = u;
                        if (x + 1 < 3) {
                            group[2] = y1;
                            group[3] = v;
                        }
                    } else if (layout.format == SourceFrameFormat::Uyvy) {
                        group[0] = u;
                        group[1] = y0;
                        if (x + 1 < 3) {
                            group[2] = v;
                            group[3] = y1;
                        }
                    } else {
                        group[0] = y0;
                        group[1] = v;
                        if (x + 1 < 3) {
                            group[2] = y1;
                            group[3] = u;
                        }
                    }
                }
            }
            break;
        case SourceFrameFormat::Unsupported:
            break;
        }
    }

    bool unchanged() const { return storage == before; }
};

void require_snapshot_unchanged_after_rejection(const SourceFrameLayout& layout) {
    OwnedSourceFrame sentinel(SourceFrameFormat::Nv12, 3, 2, 7);
    SourceFrameSnapshot snapshot;
    require(copy_source_frame_layout_to_snapshot(sentinel.layout, snapshot), "sentinel snapshot initializes");
    snapshot.capture_monotonic_ns = 1234;
    const SourceFrameSnapshot before = snapshot;
    const auto* buffer = snapshot.planes.data();
    const auto expected = validate_source_frame_layout(layout);
    SourceFrameLayoutValidation actual;
    require(!copy_source_frame_layout_to_snapshot(layout, snapshot, &actual), "invalid snapshot is rejected");
    require(actual.error == expected.error && actual.plane == expected.plane &&
                actual.actual_linesize == expected.actual_linesize &&
                actual.required_linesize == expected.required_linesize,
            "snapshot reports the exact layout validation result");
    require(snapshot.format == before.format && snapshot.width == before.width && snapshot.height == before.height &&
                snapshot.timestamp_ns == before.timestamp_ns &&
                snapshot.capture_monotonic_ns == before.capture_monotonic_ns &&
                snapshot.row_bytes == before.row_bytes && snapshot.byte_offsets == before.byte_offsets &&
                snapshot.planes == before.planes && snapshot.planes.data() == buffer,
            "rejected snapshot leaves all metadata, bytes and storage unchanged");
    require(!copy_source_frame_layout_to_snapshot(layout, snapshot), "rejection also works without validation output");
}

void require_frame_unchanged_after_rejection(const SourceFrameLayout& layout, const std::string& message) {
    require_snapshot_unchanged_after_rejection(layout);
    Frame destination;
    require(ensure_frame_rgba_buffer(destination, 2, 2, 8, 17), "sentinel destination is initialized");
    destination.rgba = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    const Frame before = destination;
    SourceFrameLayoutValidation validation;
    require(!copy_source_frame_layout_to_rgba(layout, destination, &validation), message);
    require(destination.width == before.width && destination.height == before.height &&
                destination.rgba_stride == before.rgba_stride && destination.timestamp_ns == before.timestamp_ns &&
                destination.rgba == before.rgba,
            "invalid source layout leaves destination unchanged");
}

void source_frame_layout_validation_covers_all_supported_formats() {
    struct FormatCase {
        SourceFrameFormat format;
        std::array<size_t, 3> row_bytes;
    };
    const std::array<FormatCase, 15> formats = {{{SourceFrameFormat::Rgba, {12, 0, 0}},
                                                 {SourceFrameFormat::Bgra, {12, 0, 0}},
                                                 {SourceFrameFormat::Bgrx, {12, 0, 0}},
                                                 {SourceFrameFormat::Bgr3, {9, 0, 0}},
                                                 {SourceFrameFormat::Y800, {3, 0, 0}},
                                                 {SourceFrameFormat::Nv12, {3, 4, 0}},
                                                 {SourceFrameFormat::I420, {3, 2, 2}},
                                                 {SourceFrameFormat::I422, {3, 2, 2}},
                                                 {SourceFrameFormat::I444, {3, 3, 3}},
                                                 {SourceFrameFormat::Ayuv, {12, 0, 0}},
                                                 {SourceFrameFormat::I010, {6, 4, 4}},
                                                 {SourceFrameFormat::P010, {6, 8, 0}},
                                                 {SourceFrameFormat::Yuy2, {6, 0, 0}},
                                                 {SourceFrameFormat::Uyvy, {6, 0, 0}},
                                                 {SourceFrameFormat::Yvyu, {6, 0, 0}}}};

    for (const FormatCase& format_case : formats) {
        SourceFramePlaneRequirements requirements;
        require(source_frame_plane_requirements(format_case.format, 3, 3, requirements),
                "supported format exposes requirements");
        for (size_t plane = 0; plane < 3; ++plane) {
            require(requirements.row_bytes[plane] == format_case.row_bytes[plane],
                    "format minimum row bytes match the converter access pattern");
        }

        OwnedSourceFrame exact(format_case.format, 3, 3);
        require(validate_source_frame_layout(exact.layout).valid(), "exact minimum layout is accepted");
        for (size_t plane = 0; plane < requirements.row_count.size(); ++plane) {
            if (requirements.row_count[plane] == 0) {
                require(exact.layout.data[plane] == nullptr, "unused planes are not required");
            }
        }
        Frame converted;
        require(copy_source_frame_layout_to_rgba(exact.layout, converted), "exact minimum layout converts");
        require(converted.width == 3 && converted.height == 3 && converted.rgba_stride == 12 &&
                    converted.rgba.size() == 36 && converted.timestamp_ns == 99,
                "valid conversion preserves expected destination metadata");

        OwnedSourceFrame padded(format_case.format, 3, 3, 7);
        require(copy_source_frame_layout_to_rgba(padded.layout, converted), "padded line sizes are accepted");

        OwnedSourceFrame odd_one_pixel(format_case.format, 1, 1);
        require(copy_source_frame_layout_to_rgba(odd_one_pixel.layout, converted), "1x1 layout is accepted");

        for (size_t plane = 0; plane < requirements.row_count.size(); ++plane) {
            if (requirements.row_count[plane] == 0) {
                continue;
            }

            OwnedSourceFrame missing(format_case.format, 3, 3);
            missing.layout.data[plane] = nullptr;
            require(validate_source_frame_layout(missing.layout).error == SourceFrameLayoutError::MissingPlane,
                    "every required missing plane is rejected");
            require_frame_unchanged_after_rejection(missing.layout, "missing plane rejects before conversion");

            OwnedSourceFrame short_stride(format_case.format, 3, 3);
            --short_stride.layout.linesize[plane];
            require(validate_source_frame_layout(short_stride.layout).error ==
                        SourceFrameLayoutError::InsufficientLineSize,
                    "every required short line size is rejected");
            require_frame_unchanged_after_rejection(short_stride.layout, "short line size rejects before conversion");
        }
    }
}

void source_frame_conversion_matches_frozen_base_golden_outputs() {
    struct GoldenCase {
        SourceFrameFormat format;
        std::array<uint8_t, 36> rgba;
    };
    // These 3x3 outputs were generated once by a standalone transcription of the converter at
    // b3ac98ea079188a959e2a96a07af0b2fd9245de7 and are intentionally fixed test oracles.
    const std::array<GoldenCase, 15> cases = {{
        {SourceFrameFormat::Rgba, {30, 33, 36, 39, 39, 42, 45,  48,  48,  51,  54,  57,  70,  73,  76,  79,  79,  82,
                                   85, 88, 88, 91, 94, 97, 110, 113, 116, 119, 119, 122, 125, 128, 128, 131, 134, 137}},
        {SourceFrameFormat::Bgra,
         {36, 33,  30, 255, 45, 42,  39,  255, 54,  51,  48,  255, 76,  73,  70,  255, 85,  82,
          79, 255, 94, 91,  88, 255, 116, 113, 110, 255, 125, 122, 119, 255, 134, 131, 128, 255}},
        {SourceFrameFormat::Bgrx,
         {36, 33,  30, 255, 45, 42,  39,  255, 54,  51,  48,  255, 76,  73,  70,  255, 85,  82,
          79, 255, 94, 91,  88, 255, 116, 113, 110, 255, 125, 122, 119, 255, 134, 131, 128, 255}},
        {SourceFrameFormat::Bgr3,
         {36, 33,  30, 255, 45, 42,  39,  255, 54,  51,  48,  255, 76,  73,  70,  255, 85,  82,
          79, 255, 94, 91,  88, 255, 116, 113, 110, 255, 125, 122, 119, 255, 134, 131, 128, 255}},
        {SourceFrameFormat::Y800,
         {70,  70,  70,  255, 77,  77,  77,  255, 84,  84,  84,  255, 100, 100, 100, 255, 107, 107,
          107, 255, 114, 114, 114, 255, 130, 130, 130, 255, 137, 137, 137, 255, 144, 144, 144, 255}},
        {SourceFrameFormat::Nv12,
         {130, 44,  0,   255, 138, 52,  0,   255, 161, 48,  25,  255, 165, 79,  21,  255, 173, 87,
          29,  255, 196, 83,  60,  255, 224, 93,  96,  255, 232, 102, 105, 255, 254, 98,  135, 255}},
        {SourceFrameFormat::I420,
         {130, 44,  0,   255, 138, 52,  0,   255, 161, 48,  25,  255, 165, 79,  21,  255, 173, 87,
          29,  255, 196, 83,  60,  255, 224, 93,  96,  255, 232, 102, 105, 255, 254, 98,  135, 255}},
        {SourceFrameFormat::I422,
         {130, 44,  0,   255, 138, 52,  0,   255, 161, 48,  25,  255, 189, 59,  62,  255, 197, 67,
          70,  255, 220, 63,  100, 255, 248, 73,  137, 255, 255, 82,  145, 255, 255, 78,  175, 255}},
        {SourceFrameFormat::I444,
         {130, 44,  0,   255, 152, 40,  17,  255, 175, 37,  47,  255, 189, 59,  62,  255, 211, 55,
          92,  255, 234, 52,  122, 255, 248, 73,  137, 255, 255, 70,  167, 255, 255, 67,  197, 255}},
        {SourceFrameFormat::Ayuv,
         {146, 35,  0,   110, 159, 37,  3,   113, 173, 39,  20,  116, 185, 48,  24,  123, 199, 50,
          41,  126, 212, 51,  58,  129, 224, 60,  61,  136, 238, 62,  78,  139, 251, 64,  95,  142}},
        {SourceFrameFormat::I010,
         {75, 42,  0,   255, 79, 47,  0,   255, 90, 49,  0,   255, 104, 72,  0,   255, 108, 76,
          0,  255, 119, 78,  0,  255, 154, 83,  27, 255, 158, 88,  32,  255, 169, 89,  46,  255}},
        {SourceFrameFormat::P010,
         {75, 42,  0,   255, 79, 47,  0,   255, 90, 49,  0,   255, 104, 72,  0,   255, 108, 76,
          0,  255, 119, 78,  0,  255, 154, 83,  27, 255, 158, 88,  32,  255, 169, 89,  46,  255}},
        {SourceFrameFormat::Yuy2,
         {138, 40,  0,   255, 150, 51,  0,   255, 81,  92,  25,  255, 187, 62,  47,  255, 199, 74,
          59,  255, 116, 122, 86,  255, 237, 85,  109, 255, 248, 96,  120, 255, 151, 152, 147, 255}},
        {SourceFrameFormat::Uyvy,
         {138, 40,  0,   255, 150, 51,  0,   255, 81,  92,  25,  255, 187, 62,  47,  255, 199, 74,
          59,  255, 116, 122, 86,  255, 237, 85,  109, 255, 248, 96,  120, 255, 151, 152, 147, 255}},
        {SourceFrameFormat::Yvyu,
         {138, 40,  0,   255, 150, 51,  0,   255, 169, 37,  81,  255, 187, 62,  47,  255, 199, 74,
          59,  255, 219, 64,  116, 255, 237, 85,  109, 255, 248, 96,  120, 255, 255, 92,  151, 255}},
    }};

    for (const GoldenCase& golden : cases) {
        GoldenSourceFrame minimum(golden.format, 0);
        GoldenSourceFrame padded(golden.format, 5);
        Frame minimum_output;
        Frame padded_output;
        require(copy_source_frame_layout_to_rgba(minimum.layout, minimum_output), "minimum golden fixture converts");
        require(copy_source_frame_layout_to_rgba(padded.layout, padded_output), "padded golden fixture converts");
        require(minimum_output.rgba == std::vector<uint8_t>(golden.rgba.begin(), golden.rgba.end()),
                "minimum fixture matches the frozen base RGBA bytes for format " +
                    std::to_string(static_cast<int>(golden.format)));
        require(padded_output.rgba == std::vector<uint8_t>(golden.rgba.begin(), golden.rgba.end()),
                "padded fixture matches the frozen base RGBA bytes");
        require(padded_output.rgba == minimum_output.rgba, "minimum and padded source layouts are byte-identical");
        for (const auto* source : {&minimum, &padded}) {
            SourceFrameSnapshot snapshot;
            SourceFrameLayoutValidation validation;
            require(copy_source_frame_layout_to_snapshot(source->layout, snapshot, &validation) && validation.valid(),
                    "golden snapshot accepts layout");
            Frame output;
            require(convert_source_frame_snapshot_to_rgba(snapshot, output), "golden snapshot converts");
            require(output.rgba == std::vector<uint8_t>(golden.rgba.begin(), golden.rgba.end()),
                    "snapshot matches frozen golden bytes for format " +
                        std::to_string(static_cast<int>(golden.format)));
        }
        require(minimum.unchanged() && padded.unchanged(), "conversion does not mutate source guards or padding");
    }
}

void source_frame_layout_rejects_invalid_and_overflowing_inputs() {
    OwnedSourceFrame valid(SourceFrameFormat::Rgba, 1, 1);

    require(validate_source_frame_layout(static_cast<const SourceFrameLayout*>(nullptr)).error ==
                SourceFrameLayoutError::NullLayout,
            "null source layout is rejected");

    SourceFrameLayout zero_width = valid.layout;
    zero_width.width = 0;
    require(validate_source_frame_layout(zero_width).error == SourceFrameLayoutError::InvalidDimensions,
            "zero width is rejected");
    require_frame_unchanged_after_rejection(zero_width, "zero width rejects before conversion");

    SourceFrameLayout zero_height = valid.layout;
    zero_height.height = 0;
    require(validate_source_frame_layout(zero_height).error == SourceFrameLayoutError::InvalidDimensions,
            "zero height is rejected");

    SourceFrameLayout unsupported = valid.layout;
    unsupported.format = SourceFrameFormat::Unsupported;
    require(validate_source_frame_layout(unsupported).error == SourceFrameLayoutError::UnsupportedFormat,
            "unsupported format is rejected");
    require_frame_unchanged_after_rejection(unsupported, "unsupported format rejects before conversion");

    SourceFrameLayout destination_overflow = valid.layout;
    destination_overflow.width = std::numeric_limits<uint32_t>::max();
    require(validate_source_frame_layout(destination_overflow).error == SourceFrameLayoutError::ArithmeticOverflow,
            "destination row-byte overflow is rejected");

    SourceFrameLayout row_offset_overflow = valid.layout;
    row_offset_overflow.height = 2;
    row_offset_overflow.linesize[0] = std::numeric_limits<size_t>::max();
    require(validate_source_frame_layout(row_offset_overflow).error == SourceFrameLayoutError::ArithmeticOverflow,
            "source row-offset overflow is rejected");

    require_snapshot_unchanged_after_rejection(zero_height);
    require_snapshot_unchanged_after_rejection(destination_overflow);
    require_snapshot_unchanged_after_rejection(row_offset_overflow);

    size_t result = 0;
    require(!checked_size_multiply(std::numeric_limits<size_t>::max(), 2, result),
            "checked multiplication rejects overflow");
}

void source_snapshots_preserve_pixels_ownership_and_storage() {
    const std::array<SourceFrameFormat, 15> formats = {
        SourceFrameFormat::Rgba, SourceFrameFormat::Bgra, SourceFrameFormat::Bgrx, SourceFrameFormat::Bgr3,
        SourceFrameFormat::Y800, SourceFrameFormat::Nv12, SourceFrameFormat::I420, SourceFrameFormat::I422,
        SourceFrameFormat::I444, SourceFrameFormat::Ayuv, SourceFrameFormat::I010, SourceFrameFormat::P010,
        SourceFrameFormat::Yuy2, SourceFrameFormat::Uyvy, SourceFrameFormat::Yvyu};
    const std::array<std::pair<uint32_t, uint32_t>, 5> dimensions = {{{1, 1}, {3, 2}, {2, 3}, {5, 5}, {641, 359}}};
    SourceFrameSnapshot snapshot;
    Frame converted;
    for (const auto format : formats) {
        for (const auto& dimension : dimensions) {
            for (const size_t padding : {size_t{0}, size_t{7}}) {
                OwnedSourceFrame source(format, dimension.first, dimension.second, padding);
                const auto before = source.storage;
                Frame direct;
                require(copy_source_frame_layout_to_rgba(source.layout, direct), "reference conversion succeeds");
                require(copy_source_frame_layout_to_snapshot(source.layout, snapshot), "snapshot copy succeeds");
                snapshot.capture_monotonic_ns = 123456;
                require(snapshot.has_planes(), "captured snapshot owns planes");
                SourceFramePlaneRequirements requirements;
                source_frame_plane_requirements(format, dimension.first, dimension.second, requirements);
                size_t expected_size = 0;
                for (size_t plane = 0; plane < 4; ++plane) {
                    require(snapshot.byte_offsets[plane] == expected_size &&
                                snapshot.row_bytes[plane] == requirements.row_bytes[plane],
                            "snapshot packs only active rows with exact offsets");
                    expected_size += requirements.row_bytes[plane] * requirements.row_count[plane];
                }
                require(snapshot.planes.size() == expected_size, "snapshot omits source padding and guards");
                const auto* buffer = snapshot.planes.data();
                require(copy_source_frame_layout_to_snapshot(source.layout, snapshot), "same layout recaptures");
                require(snapshot.planes.data() == buffer, "same layout retains snapshot buffer");
                snapshot.capture_monotonic_ns = 123456;
                require(convert_source_frame_snapshot_to_rgba(snapshot, converted), "snapshot converts");
                const auto* rgba_buffer = converted.rgba.data();
                require(convert_source_frame_snapshot_to_rgba(snapshot, converted), "same snapshot reconverts");
                require(converted.rgba.data() == rgba_buffer, "worker RGBA buffer is reused");
                require(converted.rgba.size() == direct.rgba.size() &&
                            std::memcmp(converted.rgba.data(), direct.rgba.data(), direct.rgba.size()) == 0,
                        "snapshot and direct conversion are memcmp-identical");
                require(converted.width == direct.width && converted.height == direct.height &&
                            converted.rgba_stride == direct.rgba_stride &&
                            converted.timestamp_ns == source.layout.timestamp_ns &&
                            converted.capture_monotonic_ns == 123456,
                        "snapshot preserves dimensions, stride and both timestamps");
                require(source.storage == before, "source planes, padding and guards remain unchanged");
                for (auto& plane : source.storage) {
                    std::fill(plane.begin(), plane.end(), uint8_t{0});
                }
                SourceFrameSnapshot copied = snapshot;
                SourceFrameSnapshot swapped = source_frame_snapshot_without_planes(9, 7, 5, 3);
                std::swap(copied, swapped);
                SourceFrameSnapshot moved = std::move(swapped);
                require(convert_source_frame_snapshot_to_rgba(moved, converted) && converted.rgba == direct.rgba,
                        "deep copy survives overwritten source, snapshot copy, swap and move");
                require(convert_source_frame_snapshot_to_rgba(snapshot, converted) && converted.rgba == direct.rgba,
                        "original snapshot also survives overwritten source");
            }
        }
    }
    // The same snapshot above grows, shrinks and changes format repeatedly.
    const auto mock = source_frame_snapshot_without_planes(17, 19, 23, 29);
    require(!mock.has_planes(), "mock snapshot has no planes");
    require(convert_source_frame_snapshot_to_rgba(mock, converted), "mock snapshot converts metadata only");
    require(converted.width == 17 && converted.height == 19 && converted.timestamp_ns == 23 &&
                converted.capture_monotonic_ns == 29 && converted.rgba.empty() && converted.rgba_stride == 0 &&
                !converted.has_rgba(),
            "mock conversion clears reused RGBA and preserves both timestamps");
}

void detection_latency_requires_one_monotonic_clock_domain() {
    double latency_ms = -1.0;
    require(detection_result_latency_ms(2'125'000'000ULL, 2'000'000'000ULL, latency_ms),
            "monotonic capture and consumption timestamps produce latency");
    require(latency_ms == 125.0, "monotonic latency is converted to milliseconds");

    require(!detection_result_latency_ms(2'000'000'000ULL, 16'900'000'000'000ULL, latency_ms),
            "a media timestamp from a different epoch is rejected");
    require(!detection_result_latency_ms(2'000'000'000ULL, 2'100'000'000ULL, latency_ms),
            "a future monotonic capture timestamp is rejected");
    require(!detection_result_latency_ms(62'000'000'001ULL, 2'000'000'000ULL, latency_ms),
            "an implausibly stale detector result is rejected");
}

void capture_schedule_waits_for_detection_interval() {
    CaptureSchedulingState state;
    state.onnx_backend = true;
    state.worker_enabled = true;
    state.now_ns = 1'050'000'000ULL;
    state.last_submit_ns = 1'000'000'000ULL;
    state.detection_interval_ms = 100;

    require(!should_capture_detection_frame(state), "capture waits until detection interval elapses");
}

void capture_schedule_waits_when_auto_framing_is_disabled() {
    CaptureSchedulingState state;
    state.auto_framing_enabled = false;
    state.onnx_backend = true;
    state.worker_enabled = true;
    state.now_ns = 1'200'000'000ULL;
    state.last_submit_ns = 1'000'000'000ULL;
    state.detection_interval_ms = 100;

    require(!should_capture_detection_frame(state), "capture is skipped while auto framing is disabled");
}

void capture_schedule_waits_when_worker_has_pending_frame() {
    CaptureSchedulingState state;
    state.onnx_backend = true;
    state.worker_enabled = true;
    state.pending_frame_available = true;
    state.now_ns = 1'200'000'000ULL;
    state.last_submit_ns = 1'000'000'000ULL;
    state.detection_interval_ms = 100;

    require(!should_capture_detection_frame(state), "capture is skipped while a worker frame is pending");
}

void capture_schedule_allows_due_onnx_frame() {
    CaptureSchedulingState state;
    state.onnx_backend = true;
    state.worker_enabled = true;
    state.now_ns = 1'200'000'000ULL;
    state.last_submit_ns = 1'000'000'000ULL;
    state.detection_interval_ms = 100;

    require(should_capture_detection_frame(state), "capture is allowed when detection is due and worker can accept it");
}

void capture_schedule_waits_when_captured_frame_is_available() {
    CaptureSchedulingState state;
    state.onnx_backend = true;
    state.worker_enabled = true;
    state.captured_frame_available = true;
    state.now_ns = 1'200'000'000ULL;
    state.last_submit_ns = 1'000'000'000ULL;
    state.detection_interval_ms = 100;

    require(!should_capture_detection_frame(state), "capture is skipped while a captured frame is waiting to submit");
}

void capture_schedule_ignores_mock_backend() {
    CaptureSchedulingState state;
    state.onnx_backend = false;
    state.worker_enabled = true;
    state.now_ns = 1'200'000'000ULL;
    state.last_submit_ns = 1'000'000'000ULL;
    state.detection_interval_ms = 100;

    require(!should_capture_detection_frame(state), "mock backend does not require RGBA capture");
}

void capture_gate_respects_configured_and_effective_intervals() {
    const ReacquisitionConfig config = reacquisition_config_for(false, 150);
    ReacquisitionRuntime runtime;
    require(capture_gate_interval_ms(config, runtime, 0.0) == 150, "zero inference keeps configured capture interval");
    require(capture_gate_interval_ms(config, runtime, 40.0) == 150, "fast inference keeps configured capture interval");
    require(capture_gate_interval_ms(config, runtime, 208.0) == 260,
            "slow inference raises capture interval to 260 ms");

    runtime.state = ReacquisitionState::OcclusionHold;
    require(effective_detection_interval_ms(config, runtime, 40.0) == 75,
            "fast burst has a shorter submission interval");
    require(capture_gate_interval_ms(config, runtime, 40.0) == 150,
            "fast burst still waits for configured capture interval");
    require(capture_gate_interval_ms(config, runtime, 208.0) == 260,
            "inference-limited burst waits for effective interval");
}

void capture_schedule_uses_capture_gate_boundaries() {
    const ReacquisitionConfig config = reacquisition_config_for(false, 150);
    const ReacquisitionRuntime runtime;
    CaptureSchedulingState state;
    state.onnx_backend = true;
    state.worker_enabled = true;
    state.last_submit_ns = 1'000'000'000ULL;
    state.detection_interval_ms = capture_gate_interval_ms(config, runtime, 208.0);
    state.now_ns = state.last_submit_ns + 170'000'000ULL;
    require(!should_capture_detection_frame(state), "slow capture is not due at 170 ms");
    state.now_ns = state.last_submit_ns + 260'000'000ULL;
    require(should_capture_detection_frame(state), "slow capture is due at 260 ms");
    state.detection_interval_ms = capture_gate_interval_ms(config, runtime, 40.0);
    state.now_ns = state.last_submit_ns + 149'999'999ULL;
    require(!should_capture_detection_frame(state), "fast capture is not due before 150 ms");
    ++state.now_ns;
    require(should_capture_detection_frame(state), "fast capture is due at 150 ms");
}

void capture_due_implies_effective_submission_interval_elapsed() {
    for (const uint32_t interval_ms : {16U, 50U, 75U, 150U, 280U, 1000U}) {
        for (const bool yolo26m : {false, true}) {
            const ReacquisitionConfig config = reacquisition_config_for(yolo26m, interval_ms);
            for (const double inference_ms : {0.0, 1.0, 40.0, 60.1, 120.0, 150.0, 208.0, 500.0}) {
                for (const auto reacquisition_state :
                     {ReacquisitionState::Stable, ReacquisitionState::Uncertain, ReacquisitionState::Reacquiring,
                      ReacquisitionState::OcclusionHold}) {
                    ReacquisitionRuntime runtime;
                    runtime.state = reacquisition_state;
                    const uint32_t effective_ms = effective_detection_interval_ms(config, runtime, inference_ms);
                    CaptureSchedulingState schedule;
                    schedule.onnx_backend = true;
                    schedule.worker_enabled = true;
                    schedule.last_submit_ns = 1'000'000'000ULL;
                    schedule.detection_interval_ms = capture_gate_interval_ms(config, runtime, inference_ms);
                    for (uint32_t elapsed_ms = 0; elapsed_ms <= 1100; ++elapsed_ms) {
                        schedule.now_ns = schedule.last_submit_ns + detection_interval_ns(elapsed_ms);
                        require(!should_capture_detection_frame(schedule) ||
                                    detection_interval_elapsed(schedule.now_ns, schedule.last_submit_ns, effective_ms),
                                "capture due implies the effective submission interval has elapsed");
                    }
                }
            }
        }
    }
}

void low_confidence_reacquisition_follows_framed_tracks() {
    std::vector<PersonTrack> tracks(2);
    tracks[0].id = 1;
    tracks[1].id = 2;
    tracks[1].low_confidence_update = true;

    require(!framed_low_confidence_update(TrackingMode::Presenter, tracks, 1, {}, 1),
            "an unlocked background track does not request presenter reacquisition");
    require(framed_low_confidence_update(TrackingMode::Presenter, tracks, 1, {2}, 1),
            "a locked track requests presenter reacquisition");
    require(!framed_low_confidence_update(TrackingMode::Presenter, tracks, -1, {}, 1),
            "an unlocked track does not request reacquisition without a presenter");

    tracks[1].low_confidence_update = false;
    tracks[0].low_confidence_update = true;
    require(framed_low_confidence_update(TrackingMode::Presenter, tracks, 1, {}, 1),
            "the presenter track requests reacquisition");

    tracks[0].low_confidence_update = false;
    require(!framed_low_confidence_update(TrackingMode::Presenter, tracks, 1, {}, 0),
            "no low-confidence update means no presenter reacquisition request");
    require(framed_low_confidence_update(TrackingMode::Group, tracks, 1, {}, 1),
            "group reacquisition follows the aggregate low-confidence count");
    require(!framed_low_confidence_update(TrackingMode::Group, tracks, 1, {}, 0),
            "a zero count does not request group reacquisition");
}

void adaptive_schedule_uses_burst_and_inference_budget() {
    ReacquisitionConfig config = reacquisition_config_for(false, 150);
    ReacquisitionRuntime runtime;
    bool limited = false;
    require(effective_detection_interval_ms(config, runtime, 40.0, &limited) == 150,
            "stable tracking uses configured interval");
    require(!limited, "normal configured interval is not budget limited");

    ReacquisitionInput hold;
    hold.now_ns = 1'000'000'000ULL;
    hold.occlusion_hold = true;
    update_reacquisition_runtime(runtime, config, hold);
    require(runtime.state == ReacquisitionState::OcclusionHold, "occlusion hold requests burst mode");
    require(effective_detection_interval_ms(config, runtime, 40.0, &limited) == 75,
            "YOLO26s occlusion hold uses 75 ms burst target");
    require(effective_detection_interval_ms(config, runtime, 120.0, &limited) == 150,
            "effective interval respects smoothed inference budget");
    require(limited, "slow inference marks scheduling as budget limited");
}

void adaptive_schedule_requires_stable_hysteresis() {
    ReacquisitionConfig config = reacquisition_config_for(true, 280);
    ReacquisitionRuntime runtime;
    ReacquisitionInput low;
    low.now_ns = 1'000'000'000ULL;
    low.low_confidence_update = true;
    update_reacquisition_runtime(runtime, config, low);
    require(runtime.state == ReacquisitionState::Reacquiring, "low active confidence enters burst mode");

    ReacquisitionInput confirmation;
    confirmation.now_ns = 1'300'000'000ULL;
    confirmation.high_confidence_confirmation = true;
    update_reacquisition_runtime(runtime, config, confirmation);
    require(runtime.state != ReacquisitionState::Stable, "minimum stable period prevents burst flapping");
    confirmation.now_ns = 2'150'000'000ULL;
    update_reacquisition_runtime(runtime, config, confirmation);
    require(runtime.state == ReacquisitionState::Stable, "several stable confirmations end burst mode");
    require(runtime.successful_reacquisitions == 1, "successful reacquisition is recorded");
}

void recovery_survives_frames_between_results() {
    constexpr uint64_t start_ns = 1'000'000'000ULL;
    for (const uint64_t frame_ns : {16'700'000ULL, 33'300'000ULL}) {
        for (const uint64_t result_ns : {75'000'000ULL, 150'000'000ULL, 280'000'000ULL}) {
            for (const bool yolo26m : {false, true}) {
                const auto config = reacquisition_config_for(yolo26m, yolo26m ? 280 : 150);
                ReacquisitionRuntime runtime;
                ReacquisitionInput input;
                input.now_ns = start_ns;
                input.stale_detection = true;
                update_reacquisition_runtime(runtime, config, input);
                uint64_t first_confirmation_ns = 0;
                uint64_t next_result_ns = start_ns + result_ns;
                uint64_t recovered_ns = 0;
                for (uint64_t now = start_ns + frame_ns; now < start_ns + 3'000'000'000ULL; now += frame_ns) {
                    input = {};
                    input.now_ns = now;
                    if (now >= next_result_ns) {
                        input.detection_update = true;
                        input.high_confidence_confirmation = true;
                        if (first_confirmation_ns == 0)
                            first_confirmation_ns = now;
                        next_result_ns += result_ns;
                    }
                    update_reacquisition_runtime(runtime, config, input);
                    if (runtime.state == ReacquisitionState::Stable) {
                        require(input.high_confidence_confirmation, "recovery finishes only on a confirming result");
                        recovered_ns = now;
                        break;
                    }
                }
                require(recovered_ns != 0, "frame-by-frame recovery completes at 60 and 30 fps");
                const uint64_t elapsed_ns = recovered_ns - first_confirmation_ns;
                const uint64_t recovery_ns = detection_interval_ns(config.stable_recovery_ms);
                require(elapsed_ns >= recovery_ns, "recovery lasts the full configured stable period");
                require(elapsed_ns <= recovery_ns + result_ns + frame_ns,
                        "recovery completes within one result interval and one frame of its deadline");
                require(runtime.successful_reacquisitions == 1, "frame-by-frame recovery records one success");
                require(runtime.last_duration_ms == (recovered_ns - start_ns) / 1'000'000ULL,
                        "recovery records the complete burst duration");
                input = {};
                input.now_ns = recovered_ns + frame_ns;
                update_reacquisition_runtime(runtime, config, input);
                require(runtime.successful_reacquisitions == 1, "neutral stable frames do not count another success");
            }
        }
    }
}

void recovery_restarts_after_failed_result_or_stale_request() {
    const auto config = reacquisition_config_for(false, 150);
    constexpr uint64_t start_ns = 1'000'000'000ULL;
    for (const bool stale_request : {false, true}) {
        ReacquisitionRuntime runtime;
        for (uint32_t elapsed_ms = 0; elapsed_ms <= 1200; elapsed_ms += 10) {
            ReacquisitionInput input;
            input.now_ns = start_ns + detection_interval_ns(elapsed_ms);
            input.stale_detection = elapsed_ms == 0 || (stale_request && elapsed_ms == 450);
            input.detection_update = elapsed_ms > 0 && elapsed_ms % 150 == 0 && !input.stale_detection;
            input.high_confidence_confirmation = input.detection_update && elapsed_ms != 450;
            update_reacquisition_runtime(runtime, config, input);
            if (elapsed_ms == 450) {
                require(runtime.stable_since_ns == 0, "failed result or renewed stale request clears recovery timer");
                require(runtime.burst_started_ns == start_ns, "renewed recovery preserves original burst start");
            }
            if (elapsed_ms < 1200)
                require(runtime.state != ReacquisitionState::Stable,
                        "restart requires full recovery after next confirmation");
        }
        require(runtime.state == ReacquisitionState::Stable, "recovery completes after restarted confirmation period");
        require(runtime.successful_reacquisitions == 1 && runtime.last_duration_ms == 1200,
                "restart records one success and full burst duration");
    }
}

void recovery_requires_a_new_confirmation_to_finish() {
    const auto config = reacquisition_config_for(false, 150);
    ReacquisitionRuntime runtime;
    for (uint32_t elapsed_ms = 0; elapsed_ms <= 5000; elapsed_ms += 10) {
        ReacquisitionInput input;
        input.now_ns = 1'000'000'000ULL + detection_interval_ns(elapsed_ms);
        input.stale_detection = elapsed_ms == 0;
        input.detection_update = elapsed_ms == 150;
        input.high_confidence_confirmation = input.detection_update;
        update_reacquisition_runtime(runtime, config, input);
        require(runtime.state != ReacquisitionState::Stable,
                "one confirmation plus neutral frames cannot finish recovery");
    }
    require(runtime.successful_reacquisitions == 0 && runtime.last_duration_ms == 0,
            "missing confirming results cannot record successful recovery");
}

void recovery_preserves_minimum_burst_duration() {
    auto config = reacquisition_config_for(false, 150);
    config.minimum_burst_ms = 1500;
    ReacquisitionRuntime runtime;
    for (uint32_t elapsed_ms = 0; elapsed_ms <= 1500; elapsed_ms += 10) {
        ReacquisitionInput input;
        input.now_ns = 1'000'000'000ULL + detection_interval_ns(elapsed_ms);
        input.stale_detection = elapsed_ms == 0;
        input.detection_update = elapsed_ms > 0 && elapsed_ms % 150 == 0;
        input.high_confidence_confirmation = input.detection_update;
        update_reacquisition_runtime(runtime, config, input);
        if (elapsed_ms < config.minimum_burst_ms)
            require(runtime.state != ReacquisitionState::Stable,
                    "confirmation period cannot bypass minimum burst duration");
    }
    require(runtime.state == ReacquisitionState::Stable && runtime.last_duration_ms == 1500,
            "confirming result can finish when both durations have elapsed");
}

} // namespace

int main() {
    try {
        debug_overlay_publication_follows_feature_state();
        frame_buffer_reuse_preserves_size_stride_and_storage();
        frame_buffer_resize_tracks_layout_changes();
        source_frame_layout_validation_covers_all_supported_formats();
        source_frame_conversion_matches_frozen_base_golden_outputs();
        source_frame_layout_rejects_invalid_and_overflowing_inputs();
        source_snapshots_preserve_pixels_ownership_and_storage();
        detection_latency_requires_one_monotonic_clock_domain();
        capture_schedule_waits_for_detection_interval();
        capture_schedule_waits_when_auto_framing_is_disabled();
        capture_schedule_waits_when_worker_has_pending_frame();
        capture_schedule_allows_due_onnx_frame();
        capture_schedule_waits_when_captured_frame_is_available();
        capture_schedule_ignores_mock_backend();
        capture_gate_respects_configured_and_effective_intervals();
        capture_schedule_uses_capture_gate_boundaries();
        capture_due_implies_effective_submission_interval_elapsed();
        low_confidence_reacquisition_follows_framed_tracks();
        adaptive_schedule_uses_burst_and_inference_budget();
        adaptive_schedule_requires_stable_hysteresis();
        recovery_survives_frames_between_results();
        recovery_restarts_after_failed_result_or_stale_request();
        recovery_requires_a_new_confirmation_to_finish();
        recovery_preserves_minimum_burst_duration();
    } catch (const std::exception& error) {
        std::cerr << "frame_pipeline_tests failed: " << error.what() << '\n';
        return 1;
    }

    std::cout << "frame_pipeline_tests passed\n";
    return 0;
}
