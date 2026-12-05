#pragma once

#include "frame_size_guard.hpp"
#include "geometry.hpp"

#include <atomic>

namespace autoframing {

enum class FramingState { Tracking, Paused, Wide, Off };
enum class FramingCommand { Pause, Resume, Wide, Presenter };
enum class FramingButton { Pause, Wide };

constexpr FramingState framing_transition(FramingState state, FramingCommand command) {
    if (state == FramingState::Off)
        return state;

    switch (command) {
    case FramingCommand::Pause:
        return FramingState::Paused;
    case FramingCommand::Resume:
        return state == FramingState::Paused ? FramingState::Tracking : state;
    case FramingCommand::Wide:
        return FramingState::Wide;
    case FramingCommand::Presenter:
        return state == FramingState::Wide ? FramingState::Tracking : state;
    }
    return state;
}

constexpr FramingState visible_framing_state(FramingState state) {
    return state == FramingState::Off ? FramingState::Tracking : state;
}

constexpr bool retains_crop_on_reset(FramingState state) {
    return state == FramingState::Paused || state == FramingState::Wide;
}

struct FramingHotkey {
    const char* name;
    const char* description_key;
};

constexpr FramingHotkey framing_hotkey(FramingCommand command) {
    switch (command) {
    case FramingCommand::Pause:
        return {"obs_auto_framing.pause", "Operator.Hotkey.Pause"};
    case FramingCommand::Resume:
        return {"obs_auto_framing.resume", "Operator.Hotkey.Resume"};
    case FramingCommand::Wide:
        return {"obs_auto_framing.wide", "Operator.Hotkey.Wide"};
    case FramingCommand::Presenter:
        return {"obs_auto_framing.presenter", "Operator.Hotkey.Presenter"};
    }
    return {};
}

inline constexpr const char* framing_status_property = "runtime_framing";

constexpr const char* framing_status_key(FramingState state, bool frame_size_mismatch = false) {
    if (state == FramingState::Off)
        return "Operator.Status.Off";
    if (state == FramingState::Tracking && frame_size_mismatch)
        return "Operator.Status.FilterOrder";
    switch (visible_framing_state(state)) {
    case FramingState::Paused:
        return "Operator.Status.Paused";
    case FramingState::Wide:
        return "Operator.Status.Wide";
    default:
        return "Operator.Status.Tracking";
    }
}

constexpr const char* framing_status_key(FramingState state, FrameSizeMismatch mismatch) {
    if (state == FramingState::Tracking && mismatch == FrameSizeMismatch::Swapped)
        return "Operator.Status.RotatedVideo";
    return framing_status_key(state, mismatch == FrameSizeMismatch::Size);
}

struct FramingButtonAction {
    const char* name;
    const char* label_key;
    FramingCommand command;
};

constexpr FramingButtonAction framing_button_action(FramingButton button, FramingState state) {
    if (button == FramingButton::Pause) {
        return state == FramingState::Paused
                   ? FramingButtonAction{"operator_pause", "Operator.Button.Resume", FramingCommand::Resume}
                   : FramingButtonAction{"operator_pause", "Operator.Button.Pause", FramingCommand::Pause};
    }
    return state == FramingState::Wide
               ? FramingButtonAction{"operator_wide", "Operator.Button.Presenter", FramingCommand::Presenter}
               : FramingButtonAction{"operator_wide", "Operator.Button.Wide", FramingCommand::Wide};
}

class FramingControl {
  public:
    FramingState state() const noexcept { return state_.load(std::memory_order_relaxed); }

    void set_enabled(bool enabled) noexcept {
        state_.store(enabled ? FramingState::Tracking : FramingState::Off, std::memory_order_relaxed);
    }

    bool hotkey(FramingCommand command, bool pressed) noexcept {
        return pressed && apply([command](FramingState) { return command; });
    }

    bool button(FramingButton button) noexcept {
        return apply([button](FramingState state) { return framing_button_action(button, state).command; });
    }

  private:
    template <typename Command> bool apply(Command select_command) noexcept {
        FramingState previous = state();
        for (;;) {
            const FramingState next = framing_transition(previous, select_command(previous));
            if (next == previous)
                return false;
            if (state_.compare_exchange_weak(previous, next, std::memory_order_relaxed))
                return true;
        }
    }

    std::atomic<FramingState> state_{FramingState::Tracking};
};

inline Rect framing_full_crop(const Size& source_size) { return {0.0f, 0.0f, source_size.width, source_size.height}; }

template <typename Move>
Rect framing_crop_step(FramingState state, const Rect& current, const Rect& full, const Rect& presenter_target,
                       Move move) {
    switch (state) {
    case FramingState::Paused:
        return current.valid() ? current : full;
    case FramingState::Off:
        return full;
    case FramingState::Wide:
        return move(full);
    case FramingState::Tracking:
        return move(presenter_target);
    }
    return current;
}

} // namespace autoframing
