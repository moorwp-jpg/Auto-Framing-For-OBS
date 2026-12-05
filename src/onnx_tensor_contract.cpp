#include "onnx_tensor_contract.hpp"

#include <climits>
#include <limits>

namespace autoframing {
namespace {

TensorContractResult reject(TensorContractReason reason, const char* detail) {
    TensorContractResult result;
    result.reason = reason;
    result.detail = detail;
    return result;
}

TensorContractResult accept() {
    TensorContractResult result;
    result.accepted = true;
    return result;
}

TensorContractResult validate_common_metadata(const TensorMetadata& metadata) {
    if (metadata.value_kind != TensorValueKind::Tensor)
        return reject(TensorContractReason::NotTensor, "the value metadata is not a tensor");
    if (metadata.element_type != TensorElementType::Float32)
        return reject(TensorContractReason::NotFloat32, "the tensor element type is not float32");
    if (metadata.shape.empty() || metadata.shape.size() > OnnxTensorContractLimits::max_tensor_rank)
        return reject(TensorContractReason::Rank, "the tensor rank is outside the supported range");
    return accept();
}

TensorContractResult checked_output_budget(size_t rows, size_t features) {
    if (rows == 0 || rows > OnnxTensorContractLimits::max_output_rows)
        return reject(TensorContractReason::Rows, "the output row count is outside the supported range");
    if (features == 0 || features > OnnxTensorContractLimits::max_output_features)
        return reject(TensorContractReason::Features, "the output feature width is outside the supported range");
    size_t elements = 0;
    if (!checked_tensor_size_multiply(rows, features, elements))
        return reject(TensorContractReason::ArithmeticOverflow, "the output shape product overflows size_t");
    TensorContractResult budget = validate_float_tensor_budget(elements, OnnxTensorContractLimits::max_output_elements,
                                                               OnnxTensorContractLimits::max_output_bytes);
    if (!budget.accepted)
        return budget;
    budget.rows = rows;
    budget.features = features;
    return budget;
}

TensorContractResult output_dimensions(const std::vector<int64_t>& shape, size_t row_axis, size_t feature_axis) {
    for (const int64_t dimension : shape) {
        if (dimension == -1)
            return reject(TensorContractReason::DynamicDimension,
                          "dynamic output dimensions are not supported before inference");
        if (dimension <= 0)
            return reject(TensorContractReason::InvalidDimension, "output dimensions must be positive");
    }
    size_t rows = 0;
    size_t features = 0;
    if (!checked_positive_dimension_to_size(shape[row_axis], rows) ||
        !checked_positive_dimension_to_size(shape[feature_axis], features))
        return reject(TensorContractReason::DimensionTooLarge, "an output dimension cannot be represented safely");
    return checked_output_budget(rows, features);
}

} // namespace

const char* tensor_contract_reason_code(TensorContractReason reason) noexcept {
    switch (reason) {
    case TensorContractReason::None:
        return "ok";
    case TensorContractReason::InputCount:
        return "input_count";
    case TensorContractReason::OutputCount:
        return "output_count";
    case TensorContractReason::InputName:
        return "input_name";
    case TensorContractReason::OutputName:
        return "output_name";
    case TensorContractReason::NotTensor:
        return "not_tensor";
    case TensorContractReason::NotFloat32:
        return "not_float32";
    case TensorContractReason::Rank:
        return "rank";
    case TensorContractReason::Batch:
        return "batch";
    case TensorContractReason::Channels:
        return "channels";
    case TensorContractReason::DynamicDimension:
        return "dynamic_dimension";
    case TensorContractReason::InvalidDimension:
        return "invalid_dimension";
    case TensorContractReason::DimensionTooLarge:
        return "dimension_too_large";
    case TensorContractReason::ArithmeticOverflow:
        return "arithmetic_overflow";
    case TensorContractReason::ElementLimit:
        return "element_limit";
    case TensorContractReason::ByteLimit:
        return "byte_limit";
    case TensorContractReason::Rows:
        return "rows";
    case TensorContractReason::Features:
        return "features";
    case TensorContractReason::UnsupportedLayout:
        return "unsupported_layout";
    case TensorContractReason::ActualShapeMismatch:
        return "actual_shape_mismatch";
    case TensorContractReason::ActualElementCountMismatch:
        return "actual_element_count_mismatch";
    case TensorContractReason::PreparedInputMismatch:
        return "prepared_input_mismatch";
    }
    return "unknown";
}

std::string tensor_contract_error_message(const TensorContractResult& result) {
    return std::string("ONNX model contract rejected (") + tensor_contract_reason_code(result.reason) +
           "): " + (result.detail.empty() ? "unsupported tensor metadata" : result.detail) + ".";
}

bool checked_tensor_size_multiply(size_t left, size_t right, size_t& product) noexcept {
    if (left != 0 && right > std::numeric_limits<size_t>::max() / left)
        return false;
    product = left * right;
    return true;
}

bool checked_positive_dimension_to_size(int64_t dimension, size_t& value) noexcept {
    if (dimension <= 0)
        return false;
    const uint64_t unsigned_dimension = static_cast<uint64_t>(dimension);
    if (unsigned_dimension > static_cast<uint64_t>(std::numeric_limits<size_t>::max()))
        return false;
    value = static_cast<size_t>(unsigned_dimension);
    return true;
}

bool checked_positive_dimension_to_int(int64_t dimension, int& value) noexcept {
    if (dimension <= 0 || dimension > static_cast<int64_t>(INT_MAX))
        return false;
    value = static_cast<int>(dimension);
    return true;
}

bool valid_tensor_name(const char* name) noexcept { return name != nullptr && name[0] != '\0'; }

TensorContractResult validate_float_tensor_budget(size_t elements, size_t maximum_elements, size_t maximum_bytes) {
    if (elements > maximum_elements)
        return reject(TensorContractReason::ElementLimit, "the tensor element count exceeds the configured budget");
    size_t bytes = 0;
    if (!checked_tensor_size_multiply(elements, sizeof(float), bytes))
        return reject(TensorContractReason::ArithmeticOverflow, "the tensor byte count overflows size_t");
    if (bytes > maximum_bytes)
        return reject(TensorContractReason::ByteLimit, "the tensor byte count exceeds the configured budget");
    TensorContractResult result = accept();
    result.element_count = elements;
    result.byte_count = bytes;
    return result;
}

TensorContractResult validate_model_io_contract(size_t input_count, bool input_name_valid, size_t output_count,
                                                bool output_name_valid) {
    if (input_count != OnnxTensorContractLimits::max_model_inputs)
        return reject(TensorContractReason::InputCount, "the model must declare exactly one input");
    if (output_count != OnnxTensorContractLimits::max_model_outputs)
        return reject(TensorContractReason::OutputCount, "the model must declare exactly one output");
    if (!input_name_valid)
        return reject(TensorContractReason::InputName, "the model input name is empty");
    if (!output_name_valid)
        return reject(TensorContractReason::OutputName, "the model output name is empty");
    return accept();
}

TensorContractResult validate_input_tensor_contract(const TensorMetadata& metadata, int default_width,
                                                    int default_height) {
    TensorContractResult common = validate_common_metadata(metadata);
    if (!common.accepted)
        return common;
    if (metadata.shape.size() != 4)
        return reject(TensorContractReason::Rank, "the input must use NCHW rank 4");
    if (default_width <= 0 || default_height <= 0 || default_width > OnnxTensorContractLimits::max_input_width ||
        default_height > OnnxTensorContractLimits::max_input_height)
        return reject(TensorContractReason::DimensionTooLarge, "the configured dynamic input default is unsupported");

    std::vector<int64_t> resolved = metadata.shape;
    const auto resolve_axis = [&resolved](size_t axis, int64_t expected, TensorContractReason mismatch,
                                          const char* detail) -> TensorContractResult {
        if (resolved[axis] == -1)
            resolved[axis] = expected;
        else if (resolved[axis] != expected)
            return reject(mismatch, detail);
        return accept();
    };
    TensorContractResult axis = resolve_axis(0, 1, TensorContractReason::Batch, "the input batch must resolve to one");
    if (!axis.accepted)
        return axis;
    axis = resolve_axis(1, 3, TensorContractReason::Channels, "the input channel count must resolve to three");
    if (!axis.accepted)
        return axis;

    for (size_t axis_index : {size_t{2}, size_t{3}}) {
        if (resolved[axis_index] == -1)
            resolved[axis_index] = axis_index == 2 ? default_height : default_width;
        else if (resolved[axis_index] < -1)
            return reject(TensorContractReason::DynamicDimension, "only the -1 dynamic sentinel is supported");
        else if (resolved[axis_index] == 0)
            return reject(TensorContractReason::InvalidDimension, "input spatial dimensions must be positive");
    }

    if (resolved[2] <= 0 || resolved[3] <= 0)
        return reject(TensorContractReason::InvalidDimension, "input spatial dimensions must be positive");
    if (resolved[2] > OnnxTensorContractLimits::max_input_height ||
        resolved[3] > OnnxTensorContractLimits::max_input_width)
        return reject(TensorContractReason::DimensionTooLarge, "input width or height exceeds the configured limit");

    int height = 0;
    int width = 0;
    if (!checked_positive_dimension_to_int(resolved[2], height) ||
        !checked_positive_dimension_to_int(resolved[3], width))
        return reject(TensorContractReason::DimensionTooLarge, "an input dimension cannot be represented as int");

    size_t elements = 1;
    for (const int64_t dimension : resolved) {
        size_t converted = 0;
        size_t product = 0;
        if (!checked_positive_dimension_to_size(dimension, converted) ||
            !checked_tensor_size_multiply(elements, converted, product))
            return reject(TensorContractReason::ArithmeticOverflow, "the input shape product overflows size_t");
        elements = product;
    }
    TensorContractResult budget = validate_float_tensor_budget(elements, OnnxTensorContractLimits::max_input_elements,
                                                               OnnxTensorContractLimits::max_input_bytes);
    if (!budget.accepted)
        return budget;
    budget.resolved_shape = std::move(resolved);
    budget.layout = TensorLayout::Nchw;
    budget.input_width = width;
    budget.input_height = height;
    return budget;
}

TensorContractResult validate_output_tensor_contract(OnnxModelContractKind model, const TensorMetadata& metadata,
                                                     std::optional<size_t> actual_element_count,
                                                     const std::vector<int64_t>* initialization_shape) {
    TensorContractResult common = validate_common_metadata(metadata);
    if (!common.accepted)
        return common;

    TensorContractResult result;
    if (model == OnnxModelContractKind::YoloXPerson) {
        if (metadata.shape.size() == 2) {
            result = output_dimensions(metadata.shape, 0, 1);
            result.layout = TensorLayout::YoloXRowsFeatures;
        } else if (metadata.shape.size() == 3) {
            if (metadata.shape[0] != 1)
                return reject(TensorContractReason::Batch, "the YOLOX output batch must be one");
            result = output_dimensions(metadata.shape, 1, 2);
            result.layout = TensorLayout::YoloXBatchRowsFeatures;
        } else {
            return reject(TensorContractReason::Rank, "YOLOX output must have rank 2 or rank 3");
        }
        if (result.accepted && result.features < 6)
            return reject(TensorContractReason::Features, "YOLOX output must contain at least six features");
    } else {
        if (metadata.shape.size() != 3)
            return reject(TensorContractReason::Rank, "the output must have rank 3");
        if (metadata.shape[0] != 1)
            return reject(TensorContractReason::Batch, "the output batch must be one");
        if (model == OnnxModelContractKind::YoloEndToEndPerson && metadata.shape[2] != 6 &&
            (metadata.shape[1] == 84 || metadata.shape[1] == 85 || metadata.shape[2] == 84 || metadata.shape[2] == 85))
            return reject(TensorContractReason::UnsupportedLayout,
                          "raw YOLO output layouts are recognized but not decoded");
        result = output_dimensions(metadata.shape, 1, 2);
        if (result.accepted && model == OnnxModelContractKind::YoloEndToEndPerson && result.features != 6)
            return reject(TensorContractReason::UnsupportedLayout,
                          "only end-to-end YOLO output shaped [1, N, 6] is supported");
        if (result.accepted && model == OnnxModelContractKind::YoloPose && result.features != 57)
            return reject(TensorContractReason::UnsupportedLayout,
                          "only YOLO pose output shaped [1, N, 57] is supported");
        result.layout = model == OnnxModelContractKind::YoloPose ? TensorLayout::YoloPose : TensorLayout::YoloEndToEnd;
    }
    if (!result.accepted)
        return result;
    result.resolved_shape = metadata.shape;
    if (initialization_shape != nullptr && metadata.shape != *initialization_shape)
        return reject(TensorContractReason::ActualShapeMismatch,
                      "the actual output shape differs from initialization metadata");
    if (actual_element_count.has_value() && *actual_element_count != result.element_count)
        return reject(TensorContractReason::ActualElementCountMismatch,
                      "the actual output element count differs from the checked shape product");
    return result;
}

TensorContractResult validate_yolox_output_grid(const TensorContractResult& output_contract, int input_width,
                                                int input_height) {
    if (!output_contract.accepted || (output_contract.layout != TensorLayout::YoloXRowsFeatures &&
                                      output_contract.layout != TensorLayout::YoloXBatchRowsFeatures)) {
        return output_contract;
    }
    if (input_width <= 0 || input_height <= 0)
        return reject(TensorContractReason::InvalidDimension, "input spatial dimensions must be positive");

    uint64_t grid_cells = 0;
    for (int stride : {8, 16, 32}) {
        grid_cells += static_cast<uint64_t>(input_width / stride) * (input_height / stride);
    }
    if (output_contract.rows == grid_cells)
        return output_contract;

    const std::string detail = "YOLOX output has " + std::to_string(output_contract.rows) + " rows, but a " +
                               std::to_string(input_width) + "x" + std::to_string(input_height) + " input needs " +
                               std::to_string(grid_cells) + " (stride 8, 16 and 32 grid cells)";
    return reject(TensorContractReason::Rows, detail.c_str());
}

TensorContractResult validate_yolox_parser_buffer(size_t rows, size_t features, size_t actual_element_count) {
    TensorContractResult result = checked_output_budget(rows, features);
    if (!result.accepted)
        return result;
    if (features < 6)
        return reject(TensorContractReason::Features, "YOLOX output must contain at least six features");
    if (actual_element_count != result.element_count)
        return reject(TensorContractReason::ActualElementCountMismatch,
                      "the YOLOX buffer size differs from rows multiplied by features");
    result.layout = TensorLayout::YoloXRowsFeatures;
    return result;
}

TensorContractResult validate_prepared_input_buffer(const TensorContractResult& input_contract,
                                                    const std::vector<int64_t>& runtime_shape,
                                                    size_t actual_element_count) {
    if (!input_contract.accepted || input_contract.layout != TensorLayout::Nchw ||
        runtime_shape != input_contract.resolved_shape || actual_element_count != input_contract.element_count)
        return reject(TensorContractReason::PreparedInputMismatch,
                      "the prepared input buffer does not match the validated runtime tensor shape");
    return input_contract;
}

} // namespace autoframing
