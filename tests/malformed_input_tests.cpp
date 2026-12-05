#include "crop_controller.hpp"
#include "onnx_tensor_contract.hpp"
#include "runtime_status.hpp"
#include "source_frame_layout.hpp"
#include "subject_lock.hpp"
#include "tracker/bytetrack_tracker.hpp"
#include "yolo_pose_postprocess.hpp"
#include "yolo_postprocess.hpp"
#include "yolox_postprocess.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

using namespace autoframing;

namespace {

constexpr uint64_t seed = 0x22003;
constexpr size_t memory_limit = 64 * 1024 * 1024;
constexpr size_t size_max = std::numeric_limits<size_t>::max();

// A bounded integer draw avoids implementation-specific std::uniform_* distributions.
size_t draw(std::mt19937_64& random, size_t count) { return static_cast<size_t>(random() % count); }

template <typename T, size_t N> T pick(std::mt19937_64& random, const std::array<T, N>& values) {
    return values[draw(random, N)];
}

struct Counts {
    size_t accepted = 0;
    size_t rejected = 0;
    size_t skipped = 0;

    void record(bool accept) { ++(accept ? accepted : rejected); }
    void add(const Counts& counts) {
        accepted += counts.accepted;
        rejected += counts.rejected;
        skipped += counts.skipped;
    }
};

std::ostream& print_counts(std::ostream& out, const Counts& counts) {
    return out << "cases=" << counts.accepted + counts.rejected + counts.skipped << " accepted=" << counts.accepted
               << " rejected=" << counts.rejected << " skipped=" << counts.skipped;
}

template <typename Describe>
void require(bool condition, std::string_view group, size_t index, const char* message, const Describe& describe) {
    if (!condition) {
        std::cerr << group << " case=" << index << " seed=0x" << std::hex << seed << std::dec << ' ' << message
                  << " inputs: ";
        describe(std::cerr);
        std::cerr << '\n';
        std::exit(EXIT_FAILURE);
    }
}

std::ostream& print_box(std::ostream& out, const Rect& box) {
    return out << '(' << box.x << ',' << box.y << ',' << box.width << ',' << box.height << ')';
}

uint32_t frame_dimension(std::mt19937_64& random, uint32_t maximum) {
    const auto choice = draw(random, 24);
    if (choice < 4)
        return static_cast<uint32_t>(choice);
    const auto first = static_cast<uint32_t>(1 + choice % 2);
    return first + 2 * static_cast<uint32_t>(draw(random, (maximum - first) / 2 + 1));
}

void source_frames(std::mt19937_64& random) {
    constexpr std::array format_names{"Rgba", "Bgra", "Bgrx", "Bgr3", "Y800", "Nv12", "I420", "I422",
                                      "I444", "Ayuv", "I010", "P010", "Yuy2", "Uyvy", "Yvyu"};
    static_assert(format_names.size() == static_cast<size_t>(SourceFrameFormat::Unsupported));
    std::array<Counts, format_names.size()> per_format{};
    Counts counts;
    constexpr size_t cases_per_format = 300;
    for (size_t format = 0; format < format_names.size(); ++format) {
        auto& results = per_format[format];
        for (size_t i = 0; i < cases_per_format; ++i) {
            SourceFrameLayout layout;
            layout.format = static_cast<SourceFrameFormat>(format);
            const uint32_t maximum_dimension = i < 10 ? 4097 : 1024;
            layout.width = frame_dimension(random, maximum_dimension);
            layout.height = frame_dimension(random, maximum_dimension);
            SourceFramePlaneRequirements requirements;
            source_frame_plane_requirements(layout.format, layout.width, layout.height, requirements);
            std::array<size_t, 4> plane_sizes{};
            std::array<bool, 4> present{};
            std::array<uint8_t, 4> fills{};
            const bool use_valid_strides = draw(random, 3) == 0;
            const size_t rgba_bytes = size_t{4} * layout.width * layout.height;
            // Account for both RGBA results, every owned input plane, and the packed snapshot.
            size_t remaining = rgba_bytes <= memory_limit / 2 ? memory_limit - 2 * rgba_bytes : 0;
            bool oversized = rgba_bytes > memory_limit / 2;
            for (size_t plane = 0; plane < plane_sizes.size(); ++plane) {
                const size_t bytes = requirements.row_bytes[plane];
                const size_t rows = requirements.row_count[plane];
                if (!rows)
                    continue;
                const std::array strides{bytes - 1, bytes, bytes + 1 + draw(random, 129), size_t{0},
                                         size_max - draw(random, 64)};
                const size_t stride = use_valid_strides ? strides[1 + draw(random, 2)] : pick(random, strides);
                layout.linesize[plane] = stride;
                present[plane] = use_valid_strides || draw(random, 8) != 0;
                fills[plane] = static_cast<uint8_t>(random());
                const size_t packed = bytes * rows;
                if (packed > remaining) {
                    oversized = true;
                    continue;
                }
                remaining -= packed;
                if (!present[plane])
                    continue;
                // The declared span ends with the last row, without unused padding behind it.
                const size_t last_row = std::min(stride, bytes);
                if (last_row > remaining || (rows > 1 && stride > (remaining - last_row) / (rows - 1))) {
                    oversized = true;
                    continue;
                }
                plane_sizes[plane] = (rows - 1) * stride + last_row;
                remaining -= plane_sizes[plane];
            }
            if (oversized) {
                ++results.skipped;
                continue;
            }
            std::array<std::unique_ptr<uint8_t[]>, 4> planes;
            for (size_t plane = 0; plane < planes.size(); ++plane) {
                if (present[plane]) {
                    planes[plane].reset(new uint8_t[plane_sizes[plane]]);
                    // Vary neighboring bytes so a row/column addressing error can change the output.
                    for (size_t byte = 0; byte < plane_sizes[plane]; ++byte)
                        planes[plane][byte] = static_cast<uint8_t>(fills[plane] + byte * 29 + byte / 251);
                    layout.data[plane] = planes[plane].get();
                }
            }
            const auto describe = [&](std::ostream& out) {
                out << format_names[format] << " format_case=" << i << " width=" << layout.width
                    << " height=" << layout.height;
                for (size_t plane = 0; plane < planes.size(); ++plane)
                    out << " plane" << plane << "=(present=" << present[plane] << ",stride=" << layout.linesize[plane]
                        << ",bytes=" << plane_sizes[plane] << ",fill=" << unsigned(fills[plane]) << ')';
            };
            const auto index = format * cases_per_format + i;
            const bool valid = validate_source_frame_layout(layout).valid();
            SourceFrameSnapshot snapshot;
            require(copy_source_frame_layout_to_snapshot(layout, snapshot) == valid, "M1", index, "snapshot copy",
                    describe);
            if (valid) {
                Frame converted;
                Frame direct;
                require(convert_source_frame_snapshot_to_rgba(snapshot, converted) && converted.width == layout.width &&
                            converted.height == layout.height && converted.rgba_stride == size_t{4} * layout.width &&
                            converted.rgba.size() == rgba_bytes,
                        "M1", index, "snapshot RGBA dimensions or size", describe);
                require(copy_source_frame_layout_to_rgba(layout, direct) && direct.rgba == converted.rgba, "M1", index,
                        "direct RGBA differs from snapshot RGBA", describe);
            }
            results.record(valid);
        }
        counts.add(results);
    }
    print_counts(std::cout << "M1 ", counts);
    for (size_t format = 0; format < format_names.size(); ++format) {
        const auto& result = per_format[format];
        std::cout << ' ' << format_names[format] << "(accepted=" << result.accepted << ",rejected=" << result.rejected
                  << ",skipped=" << result.skipped << ')';
    }
    std::cout << std::endl;
}

constexpr std::array<int64_t, 21> tensor_dimensions{std::numeric_limits<int64_t>::min(),
                                                    -2,
                                                    -1,
                                                    0,
                                                    1,
                                                    2,
                                                    3,
                                                    6,
                                                    57,
                                                    85,
                                                    300,
                                                    416,
                                                    640,
                                                    1280,
                                                    1281,
                                                    3549,
                                                    10000,
                                                    10001,
                                                    2147483647LL,
                                                    2147483648LL,
                                                    std::numeric_limits<int64_t>::max()};
constexpr std::array model_kinds{OnnxModelContractKind::YoloXPerson, OnnxModelContractKind::YoloEndToEndPerson,
                                 OnnxModelContractKind::YoloPose};

std::optional<size_t> reference_product(size_t left, size_t right) {
    size_t result = 0;
    // Add the shifted multiplicand for each set bit, checking each addition before performing it.
    for (; right; right >>= 1) {
        if (right & 1) {
            if (result > size_max - left)
                return std::nullopt;
            result += left;
        }
        if (right > 1) {
            if (left > size_max - left)
                return std::nullopt;
            left += left;
        }
    }
    return result;
}

template <typename Integer> std::optional<Integer> reference_dimension(int64_t dimension) {
    if (dimension < 1)
        return std::nullopt;
    const auto value = static_cast<uint64_t>(dimension);
    if (value > std::numeric_limits<Integer>::max())
        return std::nullopt;
    return static_cast<Integer>(value);
}

void print_shape(std::ostream& out, const std::vector<int64_t>& shape) {
    out << '[';
    for (const auto dimension : shape)
        out << ' ' << dimension;
    out << " ]";
}

TensorMetadata tensor_metadata(std::mt19937_64& random, std::vector<int64_t> typical_shape) {
    TensorMetadata metadata{TensorValueKind::Tensor, TensorElementType::Float32, std::move(typical_shape)};
    switch (draw(random, 4)) {
    case 0:
    case 1:
        metadata.shape.resize(draw(random, 7));
        for (auto& dimension : metadata.shape)
            dimension = pick(random, tensor_dimensions);
        break;
    case 2:
        metadata.shape[draw(random, metadata.shape.size())] = pick(random, tensor_dimensions);
        break;
    case 3:
        break;
    }
    if (draw(random, 5) == 0)
        metadata.element_type = TensorElementType::Other;
    if (draw(random, 13) == 0)
        metadata.value_kind = TensorValueKind::Other;
    return metadata;
}

void tensor_contracts(std::mt19937_64& random) {
    constexpr size_t cases = 5000;
    Counts counts;
    for (const auto model : model_kinds) {
        const bool yolox = model == OnnxModelContractKind::YoloXPerson;
        const int64_t features = yolox ? 85 : model == OnnxModelContractKind::YoloPose ? 57 : 6;
        for (size_t i = 0; i < cases; ++i) {
            const size_t index = static_cast<size_t>(model) * cases + i;
            const auto input = tensor_metadata(random, {1, 3, 416, 416});
            const auto output = tensor_metadata(random, {1, yolox ? 3549 : 300, features});
            const auto describe_metadata = [&](std::ostream& out) {
                out << "model=" << int(model) << " metadata_case=" << i << " defaults=416x416";
                for (const auto* metadata : {&input, &output}) {
                    out << " value_kind=" << int(metadata->value_kind)
                        << " element_type=" << int(metadata->element_type) << " shape=";
                    print_shape(out, metadata->shape);
                }
            };
            const auto input_contract = validate_input_tensor_contract(input, 416, 416);
            if (input_contract.accepted) {
                const auto& dimensions = input_contract.resolved_shape;
                require(dimensions.size() == 4 && dimensions[0] == 1 && dimensions[1] == 3 &&
                            input_contract.input_width <= 1280 && input_contract.input_height <= 1280 &&
                            input_contract.element_count <= 4915200,
                        "M2", index, "accepted input outside limits", describe_metadata);
            }
            counts.record(input_contract.accepted);
            const auto output_contract = validate_output_tensor_contract(model, output);
            if (output_contract.accepted) {
                require(output_contract.rows <= 10000 && output_contract.features <= 256 &&
                            output_contract.element_count <= 1000000,
                        "M2", index, "accepted output outside limits", describe_metadata);
            }
            counts.record(output_contract.accepted);

            auto runtime_shape = input_contract.resolved_shape;
            if (!runtime_shape.empty() && draw(random, 3) == 0)
                runtime_shape[draw(random, runtime_shape.size())] = pick(random, tensor_dimensions);
            const size_t actual = input_contract.element_count + (draw(random, 3) == 0 ? 1 : 0);
            const bool prepared = validate_prepared_input_buffer(input_contract, runtime_shape, actual).accepted;
            require(prepared == (input_contract.accepted && runtime_shape == input_contract.resolved_shape &&
                                 actual == input_contract.element_count),
                    "M2", index, "prepared input acceptance", [&](std::ostream& out) {
                        describe_metadata(out);
                        out << " runtime_shape=";
                        print_shape(out, runtime_shape);
                        out << " actual_elements=" << actual;
                    });
            counts.record(prepared);

            const auto dimension = pick(random, tensor_dimensions);
            const auto random_size = [&] {
                const std::array<size_t, 5> values{0, 1, size_max - draw(random, 8), draw(random, 16384),
                                                   static_cast<size_t>(random())};
                return pick(random, values);
            };
            const size_t left = random_size();
            const size_t right = random_size();
            size_t product = 0;
            size_t as_size = 0;
            int as_int = 0;
            const auto expected_product = reference_product(left, right);
            const auto expected_size = reference_dimension<size_t>(dimension);
            const auto expected_int = reference_dimension<int>(dimension);
            const bool multiplied = checked_tensor_size_multiply(left, right, product);
            const bool sized = checked_positive_dimension_to_size(dimension, as_size);
            const bool converted = checked_positive_dimension_to_int(dimension, as_int);
            require(multiplied == expected_product.has_value() && (!multiplied || product == *expected_product) &&
                        sized == expected_size.has_value() && (!sized || as_size == *expected_size) &&
                        converted == expected_int.has_value() && (!converted || as_int == *expected_int),
                    "M2", index, "checked arithmetic disagrees with reference", [&](std::ostream& out) {
                        out << "dimension=" << dimension << " left=" << left << " right=" << right;
                    });

            const size_t rows = draw(random, 4) == 0 ? random_size() : 1 + draw(random, 10000);
            const size_t columns = draw(random, 4) == 0 ? random_size() : 6 + draw(random, 251);
            const auto expected = reference_product(rows, columns);
            const size_t supplied = expected && draw(random, 2) == 0 ? *expected : random_size();
            const bool parser = validate_yolox_parser_buffer(rows, columns, supplied).accepted;
            const bool expected_parser = rows >= 1 && rows <= 10000 && columns >= 6 && columns <= 256 && expected &&
                                         *expected <= 1000000 && supplied == *expected;
            require(parser == expected_parser, "M2", index, "YOLOX parser buffer acceptance", [&](std::ostream& out) {
                out << "rows=" << rows << " features=" << columns << " supplied_elements=" << supplied;
            });
            counts.record(parser);
        }
    }
    print_counts(std::cout << "M2 ", counts) << " arithmetic_cases=" << cases * model_kinds.size() << std::endl;
}

float random_unit(std::mt19937_64& random) { return static_cast<float>(draw(random, 1025)) / 1024.0f; }

float tensor_outlier(std::mt19937_64& random) {
    constexpr float inf = std::numeric_limits<float>::infinity();
    constexpr float largest = std::numeric_limits<float>::max();
    constexpr float tiny = std::numeric_limits<float>::denorm_min();
    return pick(random, std::array{std::numeric_limits<float>::quiet_NaN(), inf, -inf, largest, -largest, tiny, -tiny,
                                   -1.0f, -32.0f});
}

void postprocessing(std::mt19937_64& random) {
    constexpr size_t cases = 300;
    constexpr std::array names{"YOLOX", "end-to-end YOLO", "YOLO pose"};
    const LetterboxInfo letterbox{640, 640, 640, 640};
    const Size model_input{640, 640};
    Counts counts;
    size_t boxes = 0;
    size_t outside = 0;
    for (size_t parser = 0; parser < names.size(); ++parser) {
        for (size_t i = 0; i < cases; ++i) {
            const bool yolox = parser == 0;
            const size_t rows = yolox && i < 10 ? 601 + draw(random, 3549 - 600) : 1 + draw(random, yolox ? 600 : 300);
            const size_t columns = yolox ? 6 + draw(random, 85) : parser == 1 ? 6 : 57;
            const size_t expected = rows * columns;
            const size_t count_choice = draw(random, 6);
            const size_t supplied = count_choice == 0   ? draw(random, expected)
                                    : count_choice == 1 ? expected + 1 + draw(random, columns)
                                                        : expected;
            const bool matches = supplied == expected;
            const std::vector<int64_t> shape{1, static_cast<int64_t>(rows), static_cast<int64_t>(columns)};
            std::vector<float> values(supplied);
            for (size_t offset = 0; offset < supplied; offset += columns) {
                const float x = -64 + 768 * random_unit(random);
                const float y = -64 + 768 * random_unit(random);
                const float width = 1 + 128 * random_unit(random);
                const float height = 1 + 320 * random_unit(random);
                const std::array prefix{x,
                                        y,
                                        yolox ? width : x + width,
                                        yolox ? height : y + height,
                                        random_unit(random),
                                        yolox ? random_unit(random) : 0.0f};
                const size_t available = std::min(columns, supplied - offset);
                for (size_t column = 0; column < available; ++column) {
                    if (column < prefix.size())
                        values[offset + column] = prefix[column];
                    else if (yolox || (column - 6) % 3 == 2)
                        values[offset + column] = random_unit(random);
                    else
                        values[offset + column] = -64 + 768 * random_unit(random);
                }
                if (draw(random, 3) != 0) {
                    const size_t outlier_column = draw(random, available);
                    values[offset + outlier_column] = tensor_outlier(random);
                }
            }

            const size_t index = parser * cases + i;
            auto describe = [&](std::ostream& out) {
                out << "parser=" << names[parser] << " parser_case=" << i << " rows=" << rows << " features=" << columns
                    << " elements=" << supplied << " model_input=640x640";
                out << " values[0..15]=";
                for (size_t column = 0; column < std::min(values.size(), size_t{16}); ++column)
                    out << ' ' << values[column];
            };
            const auto check_box = [&](const Rect& box, float score) {
                require(std::isfinite(box.x) && std::isfinite(box.y) && std::isfinite(box.width) &&
                            std::isfinite(box.height) && box.width > 0 && box.height > 0 && std::isfinite(score),
                        "M3", index, "malformed result box or score", [&](std::ostream& out) {
                            describe(out);
                            print_box(out << " returned_box=", box) << " score=" << score;
                        });
                ++boxes;
                outside += box.x < 0 || box.y < 0 || double(box.x) + box.width > model_input.width ||
                           double(box.y) + box.height > model_input.height;
            };
            if (parser == 2) {
                const auto result = postprocess_yolo_pose(values.data(), supplied, shape, letterbox, {0, 0, 640, 640},
                                                          model_input, 0, {})
                                        .result;
                require(result.supported == matches && result.people.size() <= rows &&
                            (matches || result.people.empty()),
                        "M3", index, "pose result count or buffer acceptance", describe);
                for (const auto& person : result.people) {
                    check_box(person.source_space_person_box, person.person_confidence);
                    for (const auto& keypoint : person.keypoints) {
                        if (keypoint.valid)
                            require(std::isfinite(keypoint.x) && std::isfinite(keypoint.y) &&
                                        std::isfinite(keypoint.confidence),
                                    "M3", index, "non-finite valid pose keypoint", describe);
                    }
                }
            } else {
                std::vector<Detection> detections;
                if (yolox) {
                    detections = postprocess_yolox_person_detections(values.data(), rows, columns, supplied, 640, 640,
                                                                     letterbox, model_input, {});
                } else {
                    auto result = postprocess_yolo_person_detections(values.data(), shape, supplied, 640, 640,
                                                                     letterbox, model_input, {});
                    require(result.supported == matches, "M3", index, "YOLO buffer acceptance", describe);
                    detections = std::move(result.detections);
                }
                require(detections.size() <= rows && (matches || detections.empty()), "M3", index,
                        "detection count or mismatched buffer returned results", describe);
                for (const auto& detection : detections)
                    check_box(detection.box, detection.confidence);
            }
            counts.record(matches);
        }
    }
    print_counts(std::cout << "M3 ", counts) << " boxes_partly_outside=" << outside << '/' << boxes << std::endl;
}

std::string random_bytes(std::mt19937_64& random, size_t length) {
    std::string result(length, '\0');
    for (auto& byte : result)
        byte = static_cast<char>(static_cast<unsigned char>(random()));
    return result;
}

void status_requests(std::mt19937_64& random) {
    constexpr std::array<std::string_view, 7> prefixes{
        "", "C:\\", "/home/", "\\\\server\\", std::string_view{"a\0b", 3}, "\xff\xfe", "\x01\x1f"};
    constexpr std::string_view replacement = "(redacted)";
    Counts counts;
    for (size_t i = 0; i < 20003; ++i) {
        const size_t prefix = i < 20000 ? draw(random, prefixes.size()) : i - 19999;
        const auto length = i < 20000 ? draw(random, 4097) : size_t{1024 * 1024};
        auto request = random_bytes(random, length);
        const auto head = prefixes[prefix].substr(0, length);
        if (!head.empty())
            request.replace(0, head.size(), head);
        std::vector<RuntimeStatusFilterEntry> filters;
        const auto filter_count = draw(random, 65);
        filters.reserve(filter_count);
        for (size_t j = 0; j < filter_count; ++j) {
            std::string name = random_bytes(random, draw(random, 33));
            if (length <= 4096 && draw(random, 16) == 0)
                name = request;
            filters.push_back({std::move(name), draw(random, 2) == 0});
        }
        const auto query = draw(random, 3);
        std::optional<std::string_view> filter_name;
        if (query == 1)
            filter_name = request;
        else if (query == 2 && !filters.empty())
            filter_name = filters[draw(random, filters.size())].name;
        const auto describe = [&](std::ostream& out) {
            out << "length=" << length << " prefix_index=" << prefix << " filters=" << filter_count
                << " query_mode=" << query << " query_bytes=" << (filter_name ? filter_name->size() : 0)
                << " request_hex[0..15]=" << std::hex;
            for (size_t offset = 0; offset < std::min(size_t{16}, length); ++offset)
                out << ' ' << static_cast<unsigned>(static_cast<unsigned char>(request[offset]));
            out << std::dec;
        };
        const auto status = validate_runtime_status_parameters(request, filter_name);
        const auto public_text = runtime_status_public_text(request, replacement);
        require(public_text == request || public_text == replacement, "M4", i, "unexpected public text", describe);
        const auto selection = select_runtime_status_filter(filters, filter_name);
        for (const auto& name : selection.names)
            require(std::any_of(filters.begin(), filters.end(), [&](const auto& entry) { return entry.name == name; }),
                    "M4", i, "selected name absent from list", describe);
        counts.record(status == RuntimeStatusError::None);
    }
    print_counts(std::cout << "M4 ", counts) << std::endl;
}

constexpr std::array floating_settings{
    std::pair{"tracking_speed", &AutoFramingSettings::tracking_speed},
    std::pair{"min_zoom", &AutoFramingSettings::min_zoom},
    std::pair{"max_zoom", &AutoFramingSettings::max_zoom},
    std::pair{"dead_zone", &AutoFramingSettings::dead_zone},
    std::pair{"detection_confidence", &AutoFramingSettings::detection_confidence},
    std::pair{"detector_score_floor", &AutoFramingSettings::detector_score_floor},
    std::pair{"nms_threshold", &AutoFramingSettings::nms_threshold},
    std::pair{"bytetrack_track_high_thresh", &AutoFramingSettings::bytetrack_track_high_thresh},
    std::pair{"bytetrack_track_low_thresh", &AutoFramingSettings::bytetrack_track_low_thresh},
    std::pair{"bytetrack_new_track_thresh", &AutoFramingSettings::bytetrack_new_track_thresh},
    std::pair{"bytetrack_match_thresh", &AutoFramingSettings::bytetrack_match_thresh},
};

constexpr std::array integer_settings{
    std::pair{"detection_interval_ms", &AutoFramingSettings::detection_interval_ms},
    std::pair{"bytetrack_track_buffer_frames", &AutoFramingSettings::bytetrack_track_buffer_frames},
    std::pair{"pose_interval_ms", &AutoFramingSettings::pose_interval_ms},
};

auto other_settings(const AutoFramingSettings& settings) {
    return std::tie(settings.auto_framing_enabled, settings.tracking_algorithm, settings.tracking_sensitivity,
                    settings.framing_preset, settings.tracking_mode, settings.debug_overlay, settings.use_mock_detector,
                    settings.detector_backend, settings.model_family, settings.detector_model_quality,
                    settings.model_path, settings.subject_lock_mode, settings.pose_framing_mode,
                    settings.pose_model_quality, settings.pose_model_path);
}

Rect random_box(std::mt19937_64& random, const Size& source) {
    constexpr float inf = std::numeric_limits<float>::infinity();
    constexpr float nan = std::numeric_limits<float>::quiet_NaN();
    Rect box{source.width * random_unit(random), source.height * random_unit(random),
             1 + source.width * 0.3f * random_unit(random), 1 + source.height * 0.5f * random_unit(random)};
    switch (draw(random, 10)) {
    case 0:
        return box;
    case 1:
        box.x = -box.x;
        return box;
    case 2:
        box.height = 1e30f;
        return box;
    case 3:
        box.width = -box.width;
        return box;
    case 4:
        box.height = -box.height;
        return box;
    case 5:
        box.x = nan;
        return box;
    case 6:
        box.width = nan;
        return box;
    case 7:
        box.y = inf;
        return box;
    case 8:
        box.height = -inf;
        return box;
    default:
        return {};
    }
}

void settings_and_crop(std::mt19937_64& random) {
    constexpr double inf = std::numeric_limits<double>::infinity();
    constexpr double nan = std::numeric_limits<double>::quiet_NaN();
    constexpr size_t settings_cases = 5000;
    constexpr size_t crop_runs = 2000;
    constexpr size_t ticks = 50;
    Counts counts;
    for (size_t i = 0; i < settings_cases; ++i) {
        AutoFramingSettings raw;
        for (const auto& [name, member] : floating_settings) {
            const double normal = 8.0 * random_unit(random);
            raw.*member = pick(random, std::array{nan, inf, -inf, 1e30, -1e30, 0.0, -normal, normal});
        }
        for (const auto& [name, member] : integer_settings) {
            // Unsigned fields cannot hold NaN or negative values. Exercise both representable extremes.
            constexpr auto max = std::numeric_limits<uint32_t>::max();
            raw.*member =
                pick(random, std::array<uint32_t, 5>{0, 1, max, max - 1, static_cast<uint32_t>(draw(random, 4001))});
        }
        const auto sanitized = sanitize_settings(raw);
        const auto repeated = sanitize_settings(sanitized);
        const auto describe = [&](std::ostream& out) {
            for (const auto& [name, member] : floating_settings)
                out << name << '=' << raw.*member << ' ';
            for (const auto& [name, member] : integer_settings)
                out << name << '=' << raw.*member << ' ';
        };
        for (const auto& [name, member] : floating_settings) {
            require(std::isfinite(sanitized.*member), "M5", i, "sanitize_settings returned a non-finite field",
                    [&](std::ostream& out) {
                        out << "field=" << name << " output=" << sanitized.*member << ' ';
                        describe(out);
                    });
            require(sanitized.*member == repeated.*member, "M5", i, "sanitize_settings is not idempotent", describe);
        }
        for (const auto& [name, member] : integer_settings)
            require(sanitized.*member == repeated.*member, "M5", i, "integer setting is not idempotent", describe);
        require(other_settings(sanitized) == other_settings(repeated), "M5", i, "other settings are not idempotent",
                describe);
        counts.record(true);
    }

    constexpr std::array states{FramingState::Tracking, FramingState::Wide, FramingState::Off, FramingState::Paused};
    for (size_t run = 0; run < crop_runs; ++run) {
        const Size source{static_cast<float>(1 + draw(random, 16384)), static_cast<float>(1 + draw(random, 16384))};
        const AutoFramingSettings settings;
        CropController controller;
        for (size_t tick = 0; tick < ticks; ++tick) {
            const auto state = pick(random, states);
            PresenterState presenter;
            presenter.kind = PresenterSubjectKind::SingleTrack;
            presenter.track_id = 1;
            presenter.subject_box = random_box(random, source);
            const double dt = pick(random, std::array{0.0, -0.25, nan, 1e9, .001 + random_unit(random) / 10.0});
            const auto crop = controller.update(source, presenter, settings, dt, state);
            const auto describe = [&](std::ostream& out) {
                out << "run=" << run << " tick=" << tick << " state=" << int(state) << " source=" << source.width << 'x'
                    << source.height << " dt=" << dt;
                print_box(out << " subject_box=", presenter.subject_box);
                print_box(out << " returned_crop=", crop);
            };
            const size_t index = settings_cases + run * ticks + tick;
            require(std::isfinite(crop.x) && std::isfinite(crop.y) && std::isfinite(crop.width) &&
                        std::isfinite(crop.height),
                    "M5", index, "non-finite crop", describe);
            if (state != FramingState::Paused) {
                const double x_tolerance = 1e-3 * source.width;
                const double y_tolerance = 1e-3 * source.height;
                require(crop.x >= -x_tolerance && crop.y >= -y_tolerance && crop.width >= 0 && crop.height >= 0 &&
                            double(crop.x) + crop.width <= source.width + x_tolerance &&
                            double(crop.y) + crop.height <= source.height + y_tolerance,
                        "M5", index, "crop outside source", describe);
            }
            counts.record(true);
        }
    }
    print_counts(std::cout << "M5 ", counts)
        << " settings=" << settings_cases << " crop_runs=" << crop_runs << " ticks_per_run=" << ticks << std::endl;
}

void tracking_and_subject_lock(std::mt19937_64& random) {
    constexpr size_t runs = 100;
    constexpr size_t frames = 200;
    constexpr Size source{1920, 1080};
    constexpr std::array modes{SubjectLockMode::Off, SubjectLockMode::AutoLockFirstSubject, SubjectLockMode::Manual};
    Counts counts;
    size_t max_live_tracks = 0;
    for (size_t run = 0; run < runs; ++run) {
        AutoFramingSettings settings;
        settings.subject_lock_mode = pick(random, modes);
        const AutoLockRules rules{true};
        ByteTrackTracker tracker;
        SubjectLockState lock;
        std::vector<Detection> detections;
        detections.reserve(200);
        for (size_t frame = 0; frame < frames; ++frame) {
            const uint64_t now_ns = (frame + 1) * 100000000ULL;
            detections.clear();
            const size_t detection_count = (frame + 1) % 50 == 0 ? 200 : draw(random, 61);
            for (size_t j = 0; j < detection_count; ++j) {
                const auto box = random_box(random, source);
                const float score =
                    pick(random, std::array{std::numeric_limits<float>::quiet_NaN(), -0.5f, 1.5f, random_unit(random)});
                detections.push_back({box, score, 0});
            }
            auto active = tracker.update(detections, now_ns, tracker_options_for_subject_lock(settings, lock));
            const auto describe = [&](std::ostream& out) {
                out << "run=" << run << " frame=" << frame << " timestamp_ns=" << now_ns
                    << " lock_mode=" << int(settings.subject_lock_mode) << " detections=" << detection_count;
                for (const auto& detection : detections)
                    print_box(out << " detection=", detection.box) << '@' << detection.confidence;
            };
            const size_t index = run * frames + frame;
            for (const auto& track : active) {
                require(std::isfinite(track.box.x) && std::isfinite(track.box.y) && std::isfinite(track.box.width) &&
                            std::isfinite(track.box.height),
                        "M6", index, "non-finite returned track box", [&](std::ostream& out) {
                            describe(out);
                            print_box(out << " returned_track=" << track.id << ':', track.box);
                        });
            }
            max_live_tracks = std::max(max_live_tracks, tracker.active_track_count());
            if (settings.subject_lock_mode == SubjectLockMode::Manual && lock.locked_track_ids.empty() &&
                !active.empty())
                reset_subject_lock(lock, lock_ids_for_tracks(active, settings.tracking_mode));
            reconcile_subject_lock_after_tracker_update(settings, detections, lock, active, now_ns, 2200, rules);
            require(lock.track_motion.size() <= 32 && lock.spots.size() <= 64, "M6", index,
                    "Subject Lock memory bounds exceeded", [&](std::ostream& out) {
                        describe(out);
                        out << " track_memory=" << lock.track_motion.size() << " spots=" << lock.spots.size();
                    });
            counts.record(!active.empty());
        }
    }
    print_counts(std::cout << "M6 ", counts) << " max_live_tracks=" << max_live_tracks << std::endl;
}

} // namespace

int main() {
    std::mt19937_64 random(seed);
    source_frames(random);
    tensor_contracts(random);
    postprocessing(random);
    status_requests(random);
    settings_and_crop(random);
    tracking_and_subject_lock(random);
}
