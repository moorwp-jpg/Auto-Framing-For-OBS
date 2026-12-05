#pragma once

#include <cstdint>
#include <optional>

namespace autoframing {

enum class FrameSizeMismatch : uint8_t { None, Size, Swapped };

class FrameSizeGuard {
  public:
    bool update(bool has_result, uint32_t frame_width, uint32_t frame_height, uint32_t target_width,
                uint32_t target_height, uint64_t now_ns) {
        if (!has_result || frame_width == 0 || frame_height == 0 || target_width == 0 || target_height == 0)
            return false;

        const FrameSizeMismatch before = mismatch();
        if (frame_width == target_width && frame_height == target_height) {
            reset();
        } else {
            kind_ = frame_width == target_height && frame_height == target_width ? FrameSizeMismatch::Swapped
                                                                                 : FrameSizeMismatch::Size;
            if (!mismatch_start_ns_)
                mismatch_start_ns_ = now_ns;
            if (now_ns - *mismatch_start_ns_ >= activation_delay_ns)
                active_ = true;
        }
        return mismatch() != before;
    }

    bool active() const { return active_; }

    FrameSizeMismatch mismatch() const { return active_ ? kind_ : FrameSizeMismatch::None; }

    void reset() {
        mismatch_start_ns_.reset();
        active_ = false;
        kind_ = FrameSizeMismatch::Size;
    }

  private:
    static constexpr uint64_t activation_delay_ns = 1'000'000'000;
    std::optional<uint64_t> mismatch_start_ns_;
    FrameSizeMismatch kind_ = FrameSizeMismatch::Size;
    bool active_ = false;
};

} // namespace autoframing
