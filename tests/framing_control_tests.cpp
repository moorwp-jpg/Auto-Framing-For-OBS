#include "crop_controller.hpp"
#include "frame_size_guard.hpp"
#include "framing_control.hpp"
#include "runtime_status.hpp"

#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>

using namespace autoframing;

namespace {

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

bool same_crop(const Rect& a, const Rect& b) { return std::memcmp(&a, &b, sizeof(Rect)) == 0; }

constexpr Size frame{1920, 960};
constexpr Rect tight{570, 240, 800, 400};
constexpr double dt = 1.0 / 30.0;

PresenterState presenter(float x) {
    PresenterState p;
    p.kind = PresenterSubjectKind::SingleTrack;
    p.track_id = 1;
    p.subject_box = {x, 300, 190, 450};
    return p;
}

void test_commands() {
    using S = FramingState;
    using C = FramingCommand;
    constexpr std::array states{S::Tracking, S::Paused, S::Wide, S::Off};
    constexpr std::array commands{C::Pause, C::Resume, C::Wide, C::Presenter};
    constexpr S expected[4][4] = {
        {S::Paused, S::Tracking, S::Wide, S::Tracking},
        {S::Paused, S::Tracking, S::Wide, S::Paused},
        {S::Paused, S::Wide, S::Wide, S::Tracking},
        {S::Off, S::Off, S::Off, S::Off},
    };
    for (size_t s = 0; s < states.size(); ++s) {
        for (size_t c = 0; c < commands.size(); ++c)
            check(framing_transition(states[s], commands[c]) == expected[s][c], "Framing state transition");
    }

    FramingControl control;
    check(!control.hotkey(C::Pause, false) && control.state() == S::Tracking, "Hotkey releases are ignored");
    check(control.hotkey(C::Pause, true) && control.state() == S::Paused, "Pause press");
    check(!control.hotkey(C::Pause, true), "Repeated pause is a no-op");
    check(control.hotkey(C::Resume, true) && control.state() == S::Tracking, "Resume press");
    check(control.hotkey(C::Wide, true) && control.state() == S::Wide, "Wide press");
    check(control.hotkey(C::Presenter, true) && control.state() == S::Tracking, "Presenter press");

    check(control.button(FramingButton::Pause) && control.state() == S::Paused, "Pause button");
    check(control.button(FramingButton::Pause) && control.state() == S::Tracking, "Resume button");
    check(control.button(FramingButton::Pause) && control.state() == S::Paused, "Pause before wide");
    check(control.button(FramingButton::Wide) && control.state() == S::Wide, "Wide replaces pause");
    check(control.button(FramingButton::Wide) && control.state() == S::Tracking, "Back to presenter button");
    check(control.button(FramingButton::Wide) && control.button(FramingButton::Pause) && control.state() == S::Paused,
          "Pause from wide");

    for (const auto command : {C::Pause, C::Wide}) {
        check(control.hotkey(C::Resume, true) || control.state() == S::Tracking, "Start following");
        check(control.hotkey(command, true), "Set the mode before turning off");
        control.set_enabled(false);
        check(control.state() == S::Off && !control.button(FramingButton::Pause) && !control.hotkey(C::Wide, true),
              "Off clears the mode and ignores commands");
        control.set_enabled(true);
        check(control.state() == S::Tracking, "Turning Auto Framing on starts tracking");
    }
}

void test_hold_and_reset() {
    const auto settings = default_settings();
    CropController crop;
    crop.restore(tight, tight, {});
    for (int i = 0; i < 300; ++i) {
        if (i == 150)
            crop.reset(FramingState::Paused);
        check(same_crop(crop.update(frame, presenter(200.0f + i * 4.0f), settings, dt, FramingState::Paused), tight),
              "Paused crop is bit-identical across moving targets and pipeline reset");
        check(same_crop(crop.target_crop(), tight), "Paused target stays on the held crop");
    }
}

void test_wide_matches_full_frame_tracking() {
    const Rect full = framing_full_crop(frame);
    for (double speed : {0.12, 0.32, 0.8}) {
        auto settings = default_settings();
        settings.tracking_speed = speed;
        settings.min_zoom = 1.5;
        settings.max_zoom = 3.0;
        settings.dead_zone = 0.4;
        CropController wide, normal;
        wide.restore(tight, tight, {});
        normal.restore(tight, tight, {});
        for (int i = 0; i < 360; ++i) {
            const auto w = wide.update(frame, presenter(220.0f + i * 2.0f), settings, dt, FramingState::Wide);
            const auto n = normal.update(frame, {}, settings, dt);
            check(same_crop(w, n), "Wide uses the same current-crop motion as tracking toward full frame");
            check(same_crop(wide.target_crop(), normal.target_crop()), "Wide uses the same target smoothing");
            check(same_crop(wide.target_diagnostics().raw_target, full), "Wide bypasses presenter zoom and dead zone");
        }
        check(wide.current_crop().width >= full.width * 0.995f, "Wide reaches full frame");
        wide.reset(FramingState::Wide);
        check(wide.current_crop().width >= full.width * 0.995f, "Wide survives a pipeline reset");
    }
}

void test_resume_from_current_crop() {
    auto settings = default_settings();
    for (FramingState mode : {FramingState::Paused, FramingState::Wide}) {
        CropController controlled, normal;
        controlled.restore(tight, tight, {});
        for (int i = 0; i < 9; ++i)
            controlled.update(frame, presenter(700), settings, dt, mode);
        const auto start = controlled.current_crop();
        normal.restore(start, start, {});
        for (int i = 0; i < 10; ++i) {
            const auto p = presenter(900.0f + i * 15.0f);
            check(same_crop(controlled.update(frame, p, settings, dt), normal.update(frame, p, settings, dt)),
                  "Resuming starts with normal tracking steps from the displayed crop");
        }
    }

    settings.min_zoom = 2.0;
    CropController crop;
    const auto full = framing_full_crop(frame);
    crop.update(frame, presenter(700), settings, dt, FramingState::Wide);
    const auto current = crop.update(frame, presenter(700), settings, dt);
    check(current.width < full.width && current.width > full.width / 2, "Minimum Zoom cannot cut on resume");
}

void test_control_text_and_status() {
    std::ifstream file(FRAMING_LOCALE_PATH);
    check(static_cast<bool>(file), "Open en-US framing locale");
    const std::string locale{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    const auto label = [&](std::string_view key, std::string_view value) {
        const auto line = "\n" + std::string(key) + "=\"" + std::string(value) + "\"";
        const auto found = locale.find(line);
        check(found != std::string::npos && locale[found + line.size()] == '\n', "Exact framing locale text");
    };

    constexpr struct {
        FramingCommand command;
        std::string_view name;
        std::string_view description;
    } hotkeys[] = {
        {FramingCommand::Pause, "obs_auto_framing.pause", "Pause auto framing"},
        {FramingCommand::Resume, "obs_auto_framing.resume", "Resume auto framing"},
        {FramingCommand::Wide, "obs_auto_framing.wide", "Return to wide shot"},
        {FramingCommand::Presenter, "obs_auto_framing.presenter", "Back to presenter"},
    };
    for (const auto& hotkey : hotkeys) {
        const auto actual = framing_hotkey(hotkey.command);
        check(actual.name == hotkey.name, "Exact OBS hotkey name");
        label(actual.description_key, hotkey.description);
    }

    constexpr struct {
        FramingState state;
        std::string_view token;
        std::string_view status;
        std::string_view pause;
        std::string_view wide;
    } modes[] = {
        {FramingState::Tracking, "tracking", "Framing: Following the presenter", "Pause framing",
         "Return to wide shot"},
        {FramingState::Paused, "paused", "Framing: Paused - holding the shot", "Resume framing", "Return to wide shot"},
        {FramingState::Wide, "wide", "Framing: Wide shot", "Pause framing", "Back to presenter"},
        {FramingState::Off, "tracking", "Framing: Off - Auto Framing is turned off", "Pause framing",
         "Return to wide shot"},
    };
    RuntimeStatusSnapshot snapshot;
    check(runtime_status_schema_version == 1, "The response extension retains schema version 1");
    for (const auto& mode : modes) {
        const auto pause = framing_button_action(FramingButton::Pause, mode.state);
        const auto wide = framing_button_action(FramingButton::Wide, mode.state);
        check(std::string_view(pause.name) == "operator_pause", "Pause property name");
        check(std::string_view(wide.name) == "operator_wide", "Wide property name");
        label(pause.label_key, mode.pause);
        label(wide.label_key, mode.wide);
        check(std::string_view(framing_status_property) == "runtime_framing", "Framing property name");
        label(framing_status_key(mode.state), mode.status);
        snapshot.operator_state = mode.state;
        check(runtime_status_fields(snapshot).operator_state == mode.token, "Published operator_state token");
    }
}

constexpr uint64_t guard_ms = 1'000'000;
constexpr uint64_t guard_second = 1'000 * guard_ms;

void test_short_frame_size_mismatch() {
    FrameSizeGuard guard;
    for (uint64_t elapsed_ms = 0; elapsed_ms <= 900; elapsed_ms += 100) {
        check(!guard.update(true, 1920, 1080, 1280, 720, elapsed_ms * guard_ms) && !guard.active(),
              "B1 a mismatch shorter than one second stays inactive");
    }
    check(!guard.update(true, 1920, 1080, 1920, 1080, guard_second) && !guard.active(),
          "B1 a matching result leaves the guard inactive");
}

void test_persistent_frame_size_mismatch() {
    FrameSizeGuard guard;
    check(!guard.update(true, 1920, 1080, 1280, 1080, 0), "B2 the first mismatch starts the timer");
    check(!guard.update(true, 1920, 1080, 1280, 1080, guard_second - 1) && !guard.active(),
          "B2 stays inactive one nanosecond before the threshold");
    check(guard.update(true, 1920, 1080, 1280, 1080, guard_second) && guard.active(),
          "B2 activates at exactly one second");
    check(!guard.update(true, 1920, 1080, 1280, 1080, 2 * guard_second) && guard.active(),
          "B2 reports activation just once");
}

void test_matching_frame_size_clears_guard() {
    FrameSizeGuard guard;
    guard.update(true, 1920, 1080, 1920, 720, 0);
    check(guard.update(true, 1920, 1080, 1920, 720, guard_second) && guard.active(), "B3 starts with an active guard");
    check(guard.update(true, 1920, 1080, 1920, 1080, guard_second + 1) && !guard.active(),
          "B3 the first match clears the guard");
    check(!guard.update(true, 1920, 1080, 1920, 1080, guard_second + 2) && !guard.active(),
          "B3 reports clearing just once");
    check(!guard.update(true, 1920, 1080, 1920, 720, 3 * guard_second) && !guard.active(),
          "B3 a later mismatch starts a fresh timer");
}

void test_missing_frame_size_results_do_nothing() {
    FrameSizeGuard guard;
    const auto check_ignored = [&](uint64_t now, bool active) {
        check(!guard.update(false, 1920, 1080, 1920, 1080, now) && guard.active() == active,
              "B4 ticks without a result leave the guard alone");
        constexpr std::array zero_sizes{
            std::array{0u, 1080u, 1280u, 720u},
            std::array{1920u, 0u, 1280u, 720u},
            std::array{1920u, 1080u, 0u, 720u},
            std::array{1920u, 1080u, 1280u, 0u},
        };
        for (const auto& sizes : zero_sizes) {
            check(!guard.update(true, sizes[0], sizes[1], sizes[2], sizes[3], now) && guard.active() == active,
                  "B4 any zero size makes the result unavailable");
        }
    };

    check_ignored(guard_second, false);
    check(!guard.update(true, 1920, 1080, 1280, 720, 2 * guard_second) && !guard.active(),
          "B4 ignored results cannot start the mismatch timer");
    check_ignored(3 * guard_second, false);
    check(guard.update(true, 1920, 1080, 1280, 720, 3 * guard_second) && guard.active(),
          "B4 a new mismatching result activates after the threshold");
    check_ignored(4 * guard_second, true);
}

void test_frame_size_guard_reset() {
    FrameSizeGuard guard;
    guard.update(true, 1920, 1080, 1280, 720, 0);
    check(guard.update(true, 1920, 1080, 1280, 720, guard_second) && guard.active(), "B5 starts with an active guard");
    guard.reset();
    check(!guard.active(), "B5 reset makes the guard inactive");
    check(!guard.update(true, 1920, 1080, 1280, 720, 2 * guard_second) && !guard.active(),
          "B5 the first mismatch after reset starts a fresh timer");
    check(guard.update(true, 1920, 1080, 1280, 720, 3 * guard_second) && guard.active(),
          "B5 activates again after a full second");
}

void test_frame_size_guard_status() {
    constexpr std::string_view filter_order_key = "Operator.Status.FilterOrder";
    check(framing_status_key(FramingState::Tracking, true) == filter_order_key, "B6 guarded Tracking status");
    check(framing_status_key(FramingState::Paused, true) == std::string_view("Operator.Status.Paused"),
          "B6 guard preserves Paused status");
    check(framing_status_key(FramingState::Wide, true) == std::string_view("Operator.Status.Wide"),
          "B6 guard preserves Wide status");
    constexpr std::string_view off_key = "Operator.Status.Off";
    check(framing_status_key(FramingState::Off, true) == off_key, "The frame-size guard preserves Off status");
    check(framing_status_key(FramingState::Off, FrameSizeMismatch::Size) == off_key,
          "A size mismatch preserves Off status");
    check(framing_status_key(FramingState::Off, FrameSizeMismatch::Swapped) == off_key,
          "Swapped dimensions preserve Off status");

    std::ifstream file(FRAMING_LOCALE_PATH);
    check(static_cast<bool>(file), "B6 opens en-US framing locale");
    const std::string locale{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    const std::string line =
        "\n" + std::string(filter_order_key) +
        "=\"Framing: Full frame - move Auto Framing above filters that crop or scale this source\"\n";
    check(locale.find(line) != std::string::npos, "B6 exact filter-order locale text");
}

void test_swapped_frame_sizes_activate_at_one_second() {
    FrameSizeGuard guard;
    check(!guard.update(true, 1920, 1080, 1080, 1920, 0) && guard.mismatch() == FrameSizeMismatch::None,
          "C1 first swapped result starts the timer");
    check(!guard.update(true, 1920, 1080, 1080, 1920, guard_second - 1) && guard.mismatch() == FrameSizeMismatch::None,
          "C1 swapped frame sizes stay inactive before one second");
    check(guard.update(true, 1920, 1080, 1080, 1920, guard_second) && guard.mismatch() == FrameSizeMismatch::Swapped,
          "C1 swapped frame sizes activate at exactly one second");
    check(!guard.update(true, 1920, 1080, 1080, 1920, 2 * guard_second) &&
              guard.mismatch() == FrameSizeMismatch::Swapped,
          "C1 reports activation once");
}

void test_other_mismatches_and_square_frame_sizes() {
    FrameSizeGuard rectangular;
    check(!rectangular.update(true, 1920, 1080, 1280, 720, 0) && rectangular.mismatch() == FrameSizeMismatch::None,
          "C2 ordinary size mismatch starts inactive");
    check(rectangular.update(true, 1920, 1080, 1280, 720, guard_second) &&
              rectangular.mismatch() == FrameSizeMismatch::Size,
          "C2 ordinary size mismatch activates as Size");

    FrameSizeGuard square;
    check(!square.update(true, 1080, 1080, 720, 720, 0) && square.mismatch() == FrameSizeMismatch::None,
          "C2 different square sizes start inactive");
    check(square.update(true, 1080, 1080, 720, 720, guard_second) && square.mismatch() == FrameSizeMismatch::Size,
          "C2 different square sizes activate as Size");

    FrameSizeGuard equal_square;
    check(!equal_square.update(true, 1080, 1080, 1080, 1080, 0), "C2 equal square sizes start inactive");
    check(!equal_square.update(true, 1080, 1080, 1080, 1080, guard_second) &&
              equal_square.mismatch() == FrameSizeMismatch::None,
          "C2 equal square sizes never activate");
}

void test_active_frame_size_mismatch_changes_kind_immediately() {
    FrameSizeGuard guard;
    guard.update(true, 1920, 1080, 1080, 1920, 0);
    check(guard.update(true, 1920, 1080, 1080, 1920, guard_second) && guard.mismatch() == FrameSizeMismatch::Swapped,
          "C3 starts with an active swapped mismatch");
    check(guard.update(true, 1920, 1080, 1280, 720, guard_second + 1) && guard.mismatch() == FrameSizeMismatch::Size,
          "C3 changing to Size reports immediately");
    check(guard.update(true, 1920, 1080, 1080, 1920, guard_second + 2) &&
              guard.mismatch() == FrameSizeMismatch::Swapped,
          "C3 changing back to Swapped reports immediately");
    check(guard.update(true, 1920, 1080, 1920, 1080, guard_second + 3) && guard.mismatch() == FrameSizeMismatch::None,
          "C3 a matching result clears the mismatch kind");
}

void test_swapped_frame_size_guard_reset_and_missing_result() {
    FrameSizeGuard guard;
    guard.update(true, 1920, 1080, 1080, 1920, 0);
    check(guard.update(true, 1920, 1080, 1080, 1920, guard_second) && guard.mismatch() == FrameSizeMismatch::Swapped,
          "C4 starts with an active swapped mismatch");

    guard.reset();
    check(guard.mismatch() == FrameSizeMismatch::None, "C4 reset clears the mismatch kind");
    check(!guard.update(true, 1920, 1080, 1080, 1920, 2 * guard_second) && guard.mismatch() == FrameSizeMismatch::None,
          "C4 a new swapped mismatch starts a fresh timer");
    check(!guard.update(true, 1920, 1080, 1080, 1920, 3 * guard_second - 1) &&
              guard.mismatch() == FrameSizeMismatch::None,
          "C4 a fresh mismatch stays inactive before one second");
    check(!guard.update(false, 1920, 1080, 1080, 1920, 3 * guard_second) && guard.mismatch() == FrameSizeMismatch::None,
          "C4 a tick without a result cannot activate the guard");
    check(guard.update(true, 1920, 1080, 1080, 1920, 3 * guard_second) &&
              guard.mismatch() == FrameSizeMismatch::Swapped,
          "C4 a swapped result activates after a fresh full second");
    check(!guard.update(false, 1920, 1080, 1920, 1080, 3 * guard_second + 1) &&
              guard.mismatch() == FrameSizeMismatch::Swapped,
          "C4 a tick without a result leaves an active mismatch alone");
}

void test_rotated_video_framing_status() {
    using Mismatch = FrameSizeMismatch;
    using State = FramingState;
    constexpr std::string_view rotated_video_key = "Operator.Status.RotatedVideo";
    check(framing_status_key(State::Tracking, Mismatch::Swapped) == rotated_video_key,
          "C5 a swapped mismatch names rotated video");
    check(framing_status_key(State::Tracking, Mismatch::Size) == std::string_view("Operator.Status.FilterOrder"),
          "C5 a size mismatch names filter order");
    check(framing_status_key(State::Tracking, Mismatch::None) == std::string_view("Operator.Status.Tracking"),
          "C5 a match gives the standard Tracking status");
    check(framing_status_key(State::Paused, Mismatch::Swapped) == std::string_view("Operator.Status.Paused"),
          "C5 a swapped mismatch preserves Paused status");
    check(framing_status_key(State::Wide, Mismatch::Swapped) == std::string_view("Operator.Status.Wide"),
          "C5 a swapped mismatch preserves Wide status");

    std::ifstream file(FRAMING_LOCALE_PATH);
    check(static_cast<bool>(file), "C5 opens en-US framing locale");
    const std::string locale{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    const std::string line =
        "\n" + std::string(rotated_video_key) +
        "=\"Framing: Full frame - this source's video is rotated, which Auto Framing does not support\"\n";
    check(locale.find(line) != std::string::npos, "C5 exact rotated-video locale text");
}

} // namespace

int main() {
    test_commands();
    test_hold_and_reset();
    test_wide_matches_full_frame_tracking();
    test_resume_from_current_crop();
    test_control_text_and_status();
    test_short_frame_size_mismatch();
    test_persistent_frame_size_mismatch();
    test_matching_frame_size_clears_guard();
    test_missing_frame_size_results_do_nothing();
    test_frame_size_guard_reset();
    test_frame_size_guard_status();
    test_swapped_frame_sizes_activate_at_one_second();
    test_other_mismatches_and_square_frame_sizes();
    test_active_frame_size_mismatch_changes_kind_immediately();
    test_swapped_frame_size_guard_reset_and_missing_result();
    test_rotated_video_framing_status();
}
