#include "onnx_tensor_contract.hpp"

#include <climits>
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
    if (!condition)
        throw std::runtime_error(message);
}

TensorMetadata tensor(std::vector<int64_t> shape) {
    return {TensorValueKind::Tensor, TensorElementType::Float32, std::move(shape)};
}

void require_reason(const TensorContractResult& result, TensorContractReason reason, const std::string& message) {
    require(!result.accepted && result.reason == reason, message);
}

void approved_inputs_and_dynamic_resolution() {
    const auto yolox = validate_input_tensor_contract(tensor({1, 3, 416, 416}), 416, 416);
    require(yolox.accepted && yolox.input_width == 416 && yolox.input_height == 416 && yolox.element_count == 519168 &&
                yolox.byte_count == 2076672,
            "approved YOLOX input contract");
    const auto yolo = validate_input_tensor_contract(tensor({1, 3, 640, 640}), 640, 640);
    require(yolo.accepted && yolo.element_count == 1228800 && yolo.byte_count == 4915200,
            "approved YOLO input contract");
    const auto pose = validate_input_tensor_contract(tensor({-1, -1, -1, -1}), 640, 640);
    require(pose.accepted && pose.resolved_shape == std::vector<int64_t>({1, 3, 640, 640}),
            "supported dynamic axes resolve deterministically");
}

void input_axes_and_signed_conversions_fail_closed() {
    require_reason(validate_input_tensor_contract(tensor({1, 3, 640}), 640, 640), TensorContractReason::Rank,
                   "wrong input rank rejected");
    require_reason(validate_input_tensor_contract(tensor({2, 3, 640, 640}), 640, 640), TensorContractReason::Batch,
                   "batch other than one rejected");
    require_reason(validate_input_tensor_contract(tensor({1, 4, 640, 640}), 640, 640), TensorContractReason::Channels,
                   "channels other than three rejected");
    require_reason(validate_input_tensor_contract(tensor({1, 3, 0, 640}), 640, 640),
                   TensorContractReason::InvalidDimension, "zero input dimension rejected");
    for (const int64_t invalid : {INT64_MIN, int64_t{-2}}) {
        require_reason(validate_input_tensor_contract(tensor({1, 3, invalid, 640}), 640, 640),
                       TensorContractReason::DynamicDimension, "unsupported negative input dimension rejected");
    }
    require(validate_input_tensor_contract(tensor({1, 3, -1, -1}), 640, 640).accepted,
            "minus-one input dimensions accepted with bounded defaults");
    require_reason(validate_input_tensor_contract(tensor({1, 3, INT64_MAX, 640}), 640, 640),
                   TensorContractReason::DimensionTooLarge, "INT64_MAX input dimension rejected");
    require_reason(validate_input_tensor_contract(tensor({1, 3, INT_MAX, 640}), 640, 640),
                   TensorContractReason::DimensionTooLarge,
                   "INT_MAX input dimension above the configured limit rejected");
    require_reason(validate_input_tensor_contract(tensor({1, 3, int64_t{INT_MAX} + 1, 640}), 640, 640),
                   TensorContractReason::DimensionTooLarge, "dimension above int rejected");
}

void centralized_limits_have_boundaries() {
    require(OnnxTensorContractLimits::max_tensor_rank == 4, "rank limit is explicit");
    require(validate_output_tensor_contract(OnnxModelContractKind::YoloXPerson, tensor({1, 1, 6})).accepted,
            "rank immediately below maximum accepted for a supported layout");
    require(validate_input_tensor_contract(tensor({1, 3, 416, 416}), 416, 416).accepted,
            "maximum tensor rank accepted for a supported layout");
    require_reason(validate_input_tensor_contract(tensor({1, 3, 1, 416, 416}), 416, 416), TensorContractReason::Rank,
                   "rank above maximum rejected");
    require(validate_input_tensor_contract(tensor({1, 3, 1279, 1279}), 416, 416).accepted,
            "input dimension immediately below maximum accepted");
    require(validate_input_tensor_contract(tensor({1, 3, 1280, 1280}), 416, 416).accepted,
            "input dimension at maximum accepted");
    require_reason(validate_input_tensor_contract(tensor({1, 3, 1281, 1280}), 416, 416),
                   TensorContractReason::DimensionTooLarge, "input dimension above maximum rejected");
    require_reason(validate_input_tensor_contract(tensor({1, 3, 1280, 1281}), 416, 416),
                   TensorContractReason::DimensionTooLarge, "input width above maximum rejected");

    const auto rows_below = validate_output_tensor_contract(OnnxModelContractKind::YoloXPerson, tensor({9999, 6}));
    const auto rows_at = validate_output_tensor_contract(OnnxModelContractKind::YoloXPerson, tensor({10000, 6}));
    require(rows_below.accepted && rows_at.accepted, "output row boundary accepted");
    require_reason(validate_output_tensor_contract(OnnxModelContractKind::YoloXPerson, tensor({10001, 6})),
                   TensorContractReason::Rows, "output rows above maximum rejected");

    require(validate_output_tensor_contract(OnnxModelContractKind::YoloXPerson, tensor({1, 255})).accepted,
            "feature width below maximum accepted");
    require(validate_output_tensor_contract(OnnxModelContractKind::YoloXPerson, tensor({1, 256})).accepted,
            "feature width at maximum accepted");
    require_reason(validate_output_tensor_contract(OnnxModelContractKind::YoloXPerson, tensor({1, 257})),
                   TensorContractReason::Features, "feature width above maximum rejected");

    const auto elements_below =
        validate_output_tensor_contract(OnnxModelContractKind::YoloXPerson, tensor({9999, 100}));
    const auto elements_at = validate_output_tensor_contract(OnnxModelContractKind::YoloXPerson, tensor({10000, 100}));
    require(elements_below.accepted && elements_at.accepted &&
                elements_at.element_count == OnnxTensorContractLimits::max_output_elements &&
                elements_at.byte_count == OnnxTensorContractLimits::max_output_bytes,
            "output element and byte budgets accept below and exact limits");
    require_reason(validate_output_tensor_contract(OnnxModelContractKind::YoloXPerson, tensor({10000, 101})),
                   TensorContractReason::ElementLimit,
                   "first representable product above output element limit rejected");

    const size_t unbounded_bytes = std::numeric_limits<size_t>::max();
    require(validate_float_tensor_budget(OnnxTensorContractLimits::max_input_elements - 1,
                                         OnnxTensorContractLimits::max_input_elements, unbounded_bytes)
                .accepted,
            "input element count immediately below limit accepted");
    require(validate_float_tensor_budget(OnnxTensorContractLimits::max_input_elements,
                                         OnnxTensorContractLimits::max_input_elements, unbounded_bytes)
                .accepted,
            "input element count at limit accepted");
    require_reason(validate_float_tensor_budget(OnnxTensorContractLimits::max_input_elements + 1,
                                                OnnxTensorContractLimits::max_input_elements, unbounded_bytes),
                   TensorContractReason::ElementLimit, "input element count above limit rejected");

    require(validate_float_tensor_budget(OnnxTensorContractLimits::max_input_elements - 1,
                                         std::numeric_limits<size_t>::max(), OnnxTensorContractLimits::max_input_bytes)
                .accepted,
            "input byte count immediately below limit accepted");
    require(validate_float_tensor_budget(OnnxTensorContractLimits::max_input_elements,
                                         std::numeric_limits<size_t>::max(), OnnxTensorContractLimits::max_input_bytes)
                .accepted,
            "input byte count at limit accepted");
    require_reason(validate_float_tensor_budget(OnnxTensorContractLimits::max_input_elements + 1,
                                                std::numeric_limits<size_t>::max(),
                                                OnnxTensorContractLimits::max_input_bytes),
                   TensorContractReason::ByteLimit, "first float payload above input byte limit rejected");

    require(validate_float_tensor_budget(OnnxTensorContractLimits::max_output_elements - 1,
                                         OnnxTensorContractLimits::max_output_elements, unbounded_bytes)
                .accepted,
            "output element count immediately below limit accepted");
    require(validate_float_tensor_budget(OnnxTensorContractLimits::max_output_elements,
                                         OnnxTensorContractLimits::max_output_elements, unbounded_bytes)
                .accepted,
            "output element count at limit accepted");
    require_reason(validate_float_tensor_budget(OnnxTensorContractLimits::max_output_elements + 1,
                                                OnnxTensorContractLimits::max_output_elements, unbounded_bytes),
                   TensorContractReason::ElementLimit, "output element count above limit rejected");
    require(validate_float_tensor_budget(OnnxTensorContractLimits::max_output_elements - 1,
                                         std::numeric_limits<size_t>::max(), OnnxTensorContractLimits::max_output_bytes)
                .accepted,
            "output byte count immediately below limit accepted");
    require(validate_float_tensor_budget(OnnxTensorContractLimits::max_output_elements,
                                         std::numeric_limits<size_t>::max(), OnnxTensorContractLimits::max_output_bytes)
                .accepted,
            "output byte count at limit accepted");
    require_reason(validate_float_tensor_budget(OnnxTensorContractLimits::max_output_elements + 1,
                                                std::numeric_limits<size_t>::max(),
                                                OnnxTensorContractLimits::max_output_bytes),
                   TensorContractReason::ByteLimit, "first float payload above output byte limit rejected");
}

void checked_arithmetic_and_conversion_boundaries() {
    size_t product = 0;
    require(checked_tensor_size_multiply(0, std::numeric_limits<size_t>::max(), product) && product == 0,
            "zero multiplication is safe");
    require(checked_tensor_size_multiply(std::numeric_limits<size_t>::max(), 1, product) &&
                product == std::numeric_limits<size_t>::max(),
            "maximum non-overflowing multiplication accepted");
    require(!checked_tensor_size_multiply(std::numeric_limits<size_t>::max(), 2, product),
            "size multiplication overflow rejected");
    require_reason(validate_float_tensor_budget(std::numeric_limits<size_t>::max(), std::numeric_limits<size_t>::max(),
                                                std::numeric_limits<size_t>::max()),
                   TensorContractReason::ArithmeticOverflow, "float byte multiplication overflow rejected");

    size_t converted_size = 0;
    int converted_int = 0;
    require(!checked_positive_dimension_to_size(INT64_MIN, converted_size) &&
                !checked_positive_dimension_to_size(-2, converted_size) &&
                !checked_positive_dimension_to_size(-1, converted_size) &&
                !checked_positive_dimension_to_size(0, converted_size),
            "non-positive signed dimensions never convert to size_t");
    require(checked_positive_dimension_to_size(1, converted_size) && converted_size == 1,
            "positive dimension converts to size_t");
    require(checked_positive_dimension_to_int(INT_MAX, converted_int) && converted_int == INT_MAX,
            "INT_MAX converts to int");
    require(!checked_positive_dimension_to_int(int64_t{INT_MAX} + 1, converted_int) &&
                !checked_positive_dimension_to_int(INT64_MAX, converted_int),
            "values above int never convert");
}

void counts_names_and_types_are_validated() {
    require(validate_model_io_contract(1, true, 1, true).accepted, "one named input and output accepted");
    require_reason(validate_model_io_contract(0, true, 1, true), TensorContractReason::InputCount,
                   "zero inputs rejected");
    require_reason(validate_model_io_contract(2, true, 1, true), TensorContractReason::InputCount,
                   "multiple inputs rejected");
    require_reason(validate_model_io_contract(std::numeric_limits<size_t>::max(), true, 1, true),
                   TensorContractReason::InputCount, "excessive input count rejected");
    require_reason(validate_model_io_contract(1, true, 0, true), TensorContractReason::OutputCount,
                   "zero outputs rejected");
    require_reason(validate_model_io_contract(1, true, 2, true), TensorContractReason::OutputCount,
                   "multiple outputs rejected");
    require_reason(validate_model_io_contract(1, true, std::numeric_limits<size_t>::max(), true),
                   TensorContractReason::OutputCount, "excessive output count rejected");
    require(valid_tensor_name("images"), "non-empty tensor name accepted");
    require(!valid_tensor_name(nullptr), "null tensor name rejected through validation seam");
    require(!valid_tensor_name(""), "empty tensor name rejected through validation seam");
    require_reason(validate_model_io_contract(1, valid_tensor_name(nullptr), 1, true), TensorContractReason::InputName,
                   "null input name rejected");
    require_reason(validate_model_io_contract(1, true, 1, valid_tensor_name("")), TensorContractReason::OutputName,
                   "empty output name rejected");

    TensorMetadata non_tensor{TensorValueKind::Other, TensorElementType::Float32, {1, 3, 640, 640}};
    TensorMetadata non_float{TensorValueKind::Tensor, TensorElementType::Other, {1, 3, 640, 640}};
    require_reason(validate_input_tensor_contract(non_tensor, 640, 640), TensorContractReason::NotTensor,
                   "non-tensor input rejected");
    require_reason(validate_input_tensor_contract(non_float, 640, 640), TensorContractReason::NotFloat32,
                   "non-float input rejected");
    non_tensor.shape = {1, 300, 6};
    non_float.shape = {1, 300, 6};
    require_reason(validate_output_tensor_contract(OnnxModelContractKind::YoloEndToEndPerson, non_tensor),
                   TensorContractReason::NotTensor, "non-tensor output rejected");
    require_reason(validate_output_tensor_contract(OnnxModelContractKind::YoloEndToEndPerson, non_float),
                   TensorContractReason::NotFloat32, "non-float output rejected");
}

void supported_and_unsupported_output_layouts() {
    const auto yolox2 = validate_output_tensor_contract(OnnxModelContractKind::YoloXPerson, tensor({3549, 85}));
    const auto yolox3 = validate_output_tensor_contract(OnnxModelContractKind::YoloXPerson, tensor({1, 3549, 85}));
    require(yolox2.accepted && yolox2.layout == TensorLayout::YoloXRowsFeatures && yolox3.accepted &&
                yolox3.layout == TensorLayout::YoloXBatchRowsFeatures,
            "YOLOX rank-2 and rank-3 layouts accepted");
    require_reason(validate_output_tensor_contract(OnnxModelContractKind::YoloXPerson, tensor({2, 3549, 85})),
                   TensorContractReason::Batch, "invalid YOLOX batch rejected");
    require_reason(validate_output_tensor_contract(OnnxModelContractKind::YoloXPerson, tensor({1, 0, 85})),
                   TensorContractReason::InvalidDimension, "zero YOLOX rows rejected");
    require_reason(validate_output_tensor_contract(OnnxModelContractKind::YoloXPerson, tensor({1, 10, 5})),
                   TensorContractReason::Features, "short YOLOX feature width rejected");

    const auto yolo = validate_output_tensor_contract(OnnxModelContractKind::YoloEndToEndPerson, tensor({1, 300, 6}));
    require(yolo.accepted && yolo.layout == TensorLayout::YoloEndToEnd, "end-to-end YOLO layout accepted");
    require_reason(validate_output_tensor_contract(OnnxModelContractKind::YoloEndToEndPerson, tensor({1, 84, 8400})),
                   TensorContractReason::UnsupportedLayout, "recognized raw YOLO layout explicitly unsupported");

    const auto pose = validate_output_tensor_contract(OnnxModelContractKind::YoloPose, tensor({1, 300, 57}));
    require(pose.accepted && pose.layout == TensorLayout::YoloPose, "pose layout accepted");
    require_reason(validate_output_tensor_contract(OnnxModelContractKind::YoloPose, tensor({1, 300, 56})),
                   TensorContractReason::UnsupportedLayout, "wrong pose feature width rejected");
    require_reason(validate_output_tensor_contract(OnnxModelContractKind::YoloPose, tensor({1, -1, 57})),
                   TensorContractReason::DynamicDimension, "unresolved dynamic output rejected before inference");
    for (const int64_t invalid : {INT64_MIN, int64_t{-2}, int64_t{0}}) {
        require_reason(validate_output_tensor_contract(OnnxModelContractKind::YoloPose, tensor({1, invalid, 57})),
                       TensorContractReason::InvalidDimension, "invalid signed output row dimension rejected");
    }
    for (const int64_t excessive : {int64_t{INT_MAX}, int64_t{INT_MAX} + 1, INT64_MAX}) {
        require_reason(validate_output_tensor_contract(OnnxModelContractKind::YoloPose, tensor({1, excessive, 57})),
                       TensorContractReason::Rows, "excessive positive output row dimension rejected");
    }
}

void yolox_output_rows_must_match_the_input_grid() {
    const auto yolox_output = [](std::vector<int64_t> shape) {
        return validate_output_tensor_contract(OnnxModelContractKind::YoloXPerson, tensor(std::move(shape)));
    };
    const auto require_unchanged = [](const TensorContractResult& expected, int input_size, const char* message) {
        const auto result = validate_yolox_output_grid(expected, input_size, input_size);
        require(result.accepted == expected.accepted && result.reason == expected.reason &&
                    result.detail == expected.detail && result.resolved_shape == expected.resolved_shape &&
                    result.layout == expected.layout && result.input_width == expected.input_width &&
                    result.input_height == expected.input_height && result.rows == expected.rows &&
                    result.features == expected.features && result.element_count == expected.element_count &&
                    result.byte_count == expected.byte_count,
                message);
    };

    const auto tiny = yolox_output({1, 3549, 85});
    const auto rank_two = yolox_output({3549, 85});
    const auto larger = yolox_output({1, 8400, 85});
    const auto six_features = yolox_output({1, 8400, 6});
    require(tiny.accepted && rank_two.accepted && larger.accepted && six_features.accepted,
            "the matching grids start with accepted YOLOX output contracts");
    require_unchanged(tiny, 416, "416x416 batched YOLOX grid accepted unchanged");
    require_unchanged(rank_two, 416, "416x416 unbatched YOLOX grid accepted unchanged");
    require_unchanged(larger, 640, "640x640 YOLOX grid accepted unchanged");
    require_unchanged(six_features, 640, "640x640 YOLOX grid with six features accepted unchanged");

    const auto pose = validate_yolox_output_grid(yolox_output({1, 300, 57}), 640, 640);
    require_reason(pose, TensorContractReason::Rows, "pose rows rejected when loading as YOLOX");
    require(tensor_contract_error_message(pose) ==
                "ONNX model contract rejected (rows): YOLOX output has 300 rows, but a 640x640 input needs 8400 "
                "(stride 8, 16 and 32 grid cells).",
            "wrong-model error reports the output rows and expected input grid");
    require_reason(validate_yolox_output_grid(yolox_output({1, 300, 6}), 640, 640), TensorContractReason::Rows,
                   "end-to-end detector rows rejected when loading as YOLOX");
    require_reason(validate_yolox_output_grid(tiny, 640, 640), TensorContractReason::Rows,
                   "416x416 YOLOX rows rejected for a 640x640 input");

    const auto rejected = yolox_output({2, 3549, 85});
    require(!rejected.accepted, "invalid batch starts with a rejected contract");
    require_unchanged(rejected, 0, "already rejected output contract returned unchanged");
    const auto end_to_end =
        validate_output_tensor_contract(OnnxModelContractKind::YoloEndToEndPerson, tensor({1, 300, 6}));
    require(end_to_end.accepted, "end-to-end output starts with an accepted contract");
    require_unchanged(end_to_end, 0, "end-to-end output layout returned unchanged");
    require_reason(validate_yolox_output_grid(tiny, 0, 416), TensorContractReason::InvalidDimension,
                   "zero input width rejected for a YOLOX grid");
}

void actual_outputs_and_prepared_inputs_are_exact() {
    const auto declared =
        validate_output_tensor_contract(OnnxModelContractKind::YoloEndToEndPerson, tensor({1, 300, 6}));
    require(validate_output_tensor_contract(OnnxModelContractKind::YoloEndToEndPerson, tensor({1, 300, 6}), 1800,
                                            &declared.resolved_shape)
                .accepted,
            "actual output matching metadata accepted");
    require_reason(validate_output_tensor_contract(OnnxModelContractKind::YoloEndToEndPerson, tensor({1, 299, 6}), 1794,
                                                   &declared.resolved_shape),
                   TensorContractReason::ActualShapeMismatch, "actual output shape mismatch rejected");
    require_reason(validate_output_tensor_contract(OnnxModelContractKind::YoloEndToEndPerson, tensor({1, 300, 6}), 1799,
                                                   &declared.resolved_shape),
                   TensorContractReason::ActualElementCountMismatch, "short actual output rejected");
    require_reason(validate_output_tensor_contract(OnnxModelContractKind::YoloEndToEndPerson, tensor({1, 300, 6}), 1801,
                                                   &declared.resolved_shape),
                   TensorContractReason::ActualElementCountMismatch, "long actual output rejected");

    const auto input = validate_input_tensor_contract(tensor({1, 3, 416, 416}), 416, 416);
    require(validate_prepared_input_buffer(input, {1, 3, 416, 416}, 519168).accepted,
            "prepared input exactly matching contract accepted");
    require_reason(validate_prepared_input_buffer(input, {1, 3, 416, 415}, 517920),
                   TensorContractReason::PreparedInputMismatch, "runtime input shape mismatch rejected");
    require_reason(validate_prepared_input_buffer(input, {1, 3, 416, 416}, 519167),
                   TensorContractReason::PreparedInputMismatch, "partial preprocessing buffer rejected");
}

void parser_budget_and_reason_codes_are_stable() {
    require(validate_yolox_parser_buffer(3549, 85, 301665).accepted, "approved YOLOX parser buffer accepted");
    require_reason(validate_yolox_parser_buffer(OnnxTensorContractLimits::max_output_rows + 1, 85, 0),
                   TensorContractReason::Rows, "excessive rows rejected before reserve");
    require_reason(validate_yolox_parser_buffer(2, 85, 169), TensorContractReason::ActualElementCountMismatch,
                   "YOLOX parser requires exact buffer product");
    const auto rejection = validate_output_tensor_contract(OnnxModelContractKind::YoloPose, tensor({1, -1, 57}));
    require(std::string(tensor_contract_reason_code(rejection.reason)) == "dynamic_dimension",
            "sanitized reason code is stable");
    const std::string message = tensor_contract_error_message(rejection);
    require(message.find("dynamic_dimension") != std::string::npos && message.find("-1") == std::string::npos,
            "sanitized contract message contains stable code without untrusted metadata");
}

} // namespace

int main() {
    try {
        approved_inputs_and_dynamic_resolution();
        input_axes_and_signed_conversions_fail_closed();
        centralized_limits_have_boundaries();
        checked_arithmetic_and_conversion_boundaries();
        counts_names_and_types_are_validated();
        supported_and_unsupported_output_layouts();
        yolox_output_rows_must_match_the_input_grid();
        actual_outputs_and_prepared_inputs_are_exact();
        parser_budget_and_reason_codes_are_stable();
    } catch (const std::exception& error) {
        std::cerr << "onnx_tensor_contract_tests failed: " << error.what() << '\n';
        return 1;
    }
    std::cout << "onnx_tensor_contract_tests passed\n";
    return 0;
}
