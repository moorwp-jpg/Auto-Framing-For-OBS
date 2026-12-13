#include "detector_preprocess.hpp"
#include "detector_preprocess_reference.hpp"
#include <chrono>
#include <cstring>
#include <iostream>
using namespace autoframing;
template <class F> double median(F f) {
    std::vector<double> times;
    for (int i = 0; i < 35; ++i) {
        const auto start = std::chrono::steady_clock::now();
        f();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        if (i >= 5)
            times.push_back(ms);
    }
    std::sort(times.begin(), times.end());
    return (times[14] + times[15]) * 0.5;
}
int main() {
    Frame frame;
    frame.width = 1920;
    frame.height = 1080;
    frame.rgba_stride = 1920 * 4;
    frame.rgba.resize(static_cast<size_t>(frame.rgba_stride) * frame.height);
    for (size_t i = 0; i < frame.rgba.size(); ++i)
        frame.rgba[i] = static_cast<uint8_t>((i * 37 + i / 13) % 256);
    bool all = true;
    for (int input : {416, 640}) {
        LetterboxInfo info;
        std::vector<float> a, b;
        double old_ms = median(
            [&] { a = reference::preprocess_rgba_to_chw(frame, input, input, info, true, 1.0f / 255.0f, nullptr); });
        double new_ms =
            median([&] { preprocess_rgba_to_chw(frame, input, input, info, true, 1.0f / 255.0f, nullptr, b); });
        bool same = a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
        all &= same;
        std::cout << input << " reference_ms=" << old_ms << " new_ms=" << new_ms << " identical=" << same << '\n';
    }
    return all ? 0 : 1;
}
