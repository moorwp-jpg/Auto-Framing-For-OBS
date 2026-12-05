#include "detector_preprocess.hpp"
#include "detector_preprocess_reference.hpp"
#include <cstring>
#include <iostream>
using namespace autoframing;
int main() {
    std::vector<float> tensor;
    for (const auto size :
         {Size{1920, 1080}, Size{1080, 1920}, Size{640, 640}, Size{641, 359}, Size{3, 2}, Size{2, 3}, Size{1, 1}}) {
        for (unsigned padding : {0u, 17u}) {
            Frame frame;
            frame.width = static_cast<uint32_t>(size.width);
            frame.height = static_cast<uint32_t>(size.height);
            frame.rgba_stride = frame.width * 4 + padding;
            frame.rgba.resize(static_cast<size_t>(frame.rgba_stride) * frame.height);
            for (size_t i = 0; i < frame.rgba.size(); ++i)
                frame.rgba[i] = static_cast<uint8_t>((i * 37 + i / 13) % 256);
            for (int input : {416, 640})
                for (bool center : {false, true})
                    for (float scale : {1.0f, 1.0f / 255.0f}) {
                        LetterboxInfo a, b;
                        const auto expected =
                            reference::preprocess_rgba_to_chw(frame, input, input, a, center, scale, nullptr);
                        if (!preprocess_rgba_to_chw(frame, input, input, b, center, scale, nullptr, tensor) ||
                            a.input_width != b.input_width || a.input_height != b.input_height ||
                            a.resized_width != b.resized_width || a.resized_height != b.resized_height ||
                            a.scale != b.scale || a.pad_x != b.pad_x || a.pad_y != b.pad_y ||
                            expected.size() != tensor.size() ||
                            std::memcmp(expected.data(), tensor.data(), tensor.size() * sizeof(float)) != 0) {
                            std::cerr << "preprocess mismatch " << frame.width << 'x' << frame.height << ' ' << input
                                      << '\n';
                            return 1;
                        }
                    }
            WorkerCancellationCoordinator cancellation;
            cancellation.request_stop();
            LetterboxInfo info;
            if (preprocess_rgba_to_chw(frame, 416, 416, info, false, 1.0f, &cancellation, tensor))
                return 2;
        }
    }
    std::cout << "All tensors and LetterboxInfo fields identical; reuse and cancellation passed\n";
}
