#include "replay.hpp"

#include <array>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>

using namespace autoframing;
using namespace autoframing::composition_replay;

namespace {
void require(bool condition, const std::string& message) {
    if (!condition)
        throw std::runtime_error(message);
}
bool equal(const Rect& a, const Rect& b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}
struct Session {
    std::string v1 = runtime_observation_csv_header() + "\n";
    std::string v5 = presenter_state_csv_header() + "\n";
    std::vector<CropTargetDiagnostics> diagnostics;
    size_t rows = 0;
};

Session make_session(bool drops, bool repeat_gap) {
    Session result;
    CropController controller;
    std::mt19937 rng(1701);
    std::uniform_real_distribution<float> random(0.0f, 1.0f);
    const std::array<FramingPreset, 4> presets{FramingPreset::Tight, FramingPreset::Balanced, FramingPreset::Headroom,
                                               FramingPreset::FullBody};
    RuntimeObservationSample held;
    for (uint64_t i = 0; i < 900; ++i) {
        RuntimeObservationSample s;
        s.observation_timestamp_ns = (i + 1) * UINT64_C(16666667);
        s.source_width = i < 4 ? 16 : 1920;
        s.source_height = i < 4 ? 16 : 1080;
        if (i == 250)
            s.source_width = 0;
        auto& p = s.presenter_state;
        p.kind = i % 19 == 0   ? PresenterSubjectKind::None
                 : i % 13 == 0 ? PresenterSubjectKind::Group
                               : PresenterSubjectKind::SingleTrack;
        p.track_id = p.kind == PresenterSubjectKind::SingleTrack ? 7 : 0;
        if (p.kind != PresenterSubjectKind::None)
            p.subject_box = {random(rng) * 1400, random(rng) * 650, 80 + random(rng) * 240, 180 + random(rng) * 500};
        p.pose_usable = i % 3 != 0;
        p.pose_anchor.valid = i % 7 != 0;
        p.pose_anchor.method = static_cast<PoseAnchorMethod>(i % 5);
        p.pose_anchor.anchor_x = p.subject_box.center_x() + random(rng) * 30;
        p.pose_anchor.anchor_y = p.subject_box.y + random(rng) * 100;
        p.pose_anchor.estimated_head_top = p.subject_box.y + random(rng) * 15;
        p.pose_anchor.shoulder_width = 60 + random(rng) * 80;
        p.pose_anchor.head_center_x = p.pose_anchor.anchor_x;
        p.pose_anchor.head_center_y = p.pose_anchor.anchor_y;
        p.pose_anchor.confidence = .8765432f;
        p.pose_anchor.body.derived = true;
        p.pose_anchor.body.person_confidence = .7654321f;
        p.pose_anchor.body.head = {12.25f, 13.5f, .75f, 3, true};
        p.pose_anchor.body.shoulders = {14.25f, 15.5f, .875f, 2, true};
        p.pose_anchor.body.hips = {16.25f, 17.5f, .75f, 2, true};
        p.pose_anchor.body.knees = {18.25f, 19.5f, .75f, 2, true};
        p.pose_anchor.body.ankles = {20.25f, 21.5f, .75f, 2, true};
        p.pose_anchor.body.shoulder_width = 110.25f;
        p.pose_anchor.body.hip_width = 90.25f;
        p.pose_anchor.body.torso_length = 140.25f;
        p.pose_anchor.body.facing = static_cast<PoseFacing>(i % 5);
        p.pose_anchor.body.facing_offset = .125f;
        p.edges = presenter_edges(p.subject_box, {1920, 1080});
        p.motion = {true, 123.25f, -45.5f, 12.25f, 13.5f};
        p.body_estimate = {static_cast<PresenterPosture>(i % 4),     true,   .625, true, 140.25,
                           static_cast<PresenterScaleSource>(i % 3), 123.25, 2.25};
        auto& r = s.crop_replay;
        r.framing_preset = presets[i % 4];
        r.tick_seconds = .009876543f + random(rng) * .03f;
        r.min_zoom = 1.0 + static_cast<double>(random(rng)) * .1;
        r.max_zoom = 2.123456789012345 + random(rng) * 3.0;
        r.dead_zone = .123456789012345 + random(rng) * .2;
        r.tracking_speed = .123456789012345 + random(rng) * .7;
        if (repeat_gap && i == 20)
            held = s;
        if (repeat_gap && (i == 21 || i == 22)) {
            p = held.presenter_state;
            r = held.crop_replay;
        }
        if (i >= 300 && i < 760) {
            p.kind = PresenterSubjectKind::SingleTrack;
            p.subject_box = {800, 260, 300, 700};
            p.pose_anchor.anchor_x = 960;
            p.pose_anchor.body.facing = i < 312 ? PoseFacing::Front : PoseFacing::Right;
            p.pose_anchor.shoulder_width = i < 312 ? 180 : 50;
            p.track_id = 9;
            p.pose_usable = i < 330 || i >= 750;
            p.pose_anchor.valid = true;
            r.framing_preset = FramingPreset::Headroom;
            r.tick_seconds = .05f;
        } else {
            p.track_id = 7 + static_cast<int>(i / 127);
        }
        if (i == 200)
            controller.reset();
        r.steady = controller.steady_state();
        r.had_crop = controller.has_crop();
        r.prev_current = controller.current_crop();
        r.prev_target = controller.target_crop();
        r.crop_update_sequence = i + 1;
        Input input;
        input.replay = r;
        s.current_crop = controller.update({static_cast<float>(s.source_width), static_cast<float>(s.source_height)}, p,
                                           input.settings(), static_cast<double>(r.tick_seconds));
        s.target_crop = controller.target_crop();
        const bool drop = drops && (repeat_gap ? (i == 20 || i == 21) : (i > 5 && i < 195 && i % 7 == 0));
        if (drop)
            continue;
        const auto sequence = ++result.rows;
        const std::string id = "seeded,\"quoted\" session";
        result.v1 += serialize_runtime_observation_sample(id, sequence, s, {}) + "\n";
        result.v5 += serialize_presenter_state_sample(id, sequence, s) + "\n";
        result.diagnostics.push_back(controller.target_diagnostics());
    }
    return result;
}

std::vector<Input> read(const Session& session) {
    std::istringstream a(session.v1), b(session.v5);
    return read_session(a, b);
}

void verify_session(const Session& session, bool free_exact) {
    const auto rows = read(session);
    require(rows.size() == session.rows, "reader processes all source geometries and all paired rows");
    Replay onestep(Mode::OneStep), free(Mode::Free);
    size_t resets = 0, gaps = 0;
    uint64_t previous = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& row = rows[i];
        const auto one = onestep.update(row);
        const auto continuous = free.update(row);
        require(equal(one.current, row.recorded_current) && equal(one.target, row.recorded_target),
                "onestep must reproduce current and target exactly at row " + std::to_string(i));
        const auto& d = session.diagnostics[i];
        require(one.diagnostics.branch == d.branch && equal(one.diagnostics.intent, d.intent) &&
                    equal(one.diagnostics.raw_target, d.raw_target),
                "onestep diagnostics exact");
        require(one.reset == !row.replay.had_crop && one.reseeded == row.replay.had_crop,
                "onestep reports actual restore/reset operations");
        require(!continuous.reseeded && continuous.reset == !row.replay.had_crop, "free never restores");
        if (free_exact)
            require(equal(continuous.current, row.recorded_current) && equal(continuous.target, row.recorded_target),
                    "free exact for no drops or k repeated current inputs at row " + std::to_string(i));
        resets += one.reset;
        gaps += previous != 0 && row.replay.crop_update_sequence - previous > 1;
        previous = row.replay.crop_update_sequence;
        std::ostringstream out;
        write_result(out, one);
        const auto cells = csv_cells(out.str().substr(0, out.str().size() - 1));
        require(cells.size() == 21, "replay output column count");
        for (size_t j = 0; j < 4; ++j) {
            const auto rect = std::array<Rect, 4>{d.intent, d.raw_target, one.target, one.current}[j];
            const std::array<float, 4> values{rect.x, rect.y, rect.width, rect.height};
            for (size_t k = 0; k < 4; ++k) {
                float parsed = 0;
                const auto& cell = cells[5 + j * 4 + k];
                const auto result = std::from_chars(cell.data(), cell.data() + cell.size(), parsed);
                require(result.ec == std::errc{} && parsed == values[k], "output float round-trip");
            }
        }
    }
    require(resets >= 3, "first row, explicit mid-run reset and invalid-source reset exercised");
    if (session.rows < 900)
        require(gaps > 0, "dropped rows leave update sequence gaps");
    std::cout << "Exact replay: " << rows.size() << " rows, onestep; free=" << free_exact << ", gaps=" << gaps
              << ", resets=" << resets << '\n';
}

template <typename F> void rejects(F action, const std::string& message) {
    bool rejected = false;
    try {
        action();
    } catch (const std::exception&) {
        rejected = true;
    }
    require(rejected, message);
}

void pairing_errors_are_rejected() {
    auto good = make_session(false, false);
    auto bad = good;
    const auto first = bad.v5.find('\n') + 1;
    bad.v5.erase(first, bad.v5.find('\n', first) - first + 1);
    rejects([&] { read(bad); }, "missing sidecar pair must be an error");
    bad = good;
    const auto start = bad.v1.find('\n') + 1;
    bad.v1.erase(start, bad.v1.find('\n', start) - start + 1);
    rejects([&] { read(bad); }, "unpaired sidecar row must be an error");
    bad = good;
    bad.v5 += good.v5.substr(first, good.v5.find('\n', first) - first + 1);
    rejects([&] { read(bad); }, "duplicate sidecar sequence must be an error");
    bad = good;
    bad.v5.replace(0, 14, "broken_header_");
    rejects([&] { read(bad); }, "unexpected v5 header must be an error");
    require(csv_cells("a,\"b,c\",\"d\"\"e\",").size() == 4, "quoted CSV cells and empty trailing field");
    rejects([] { csv_cells("\"unterminated"); }, "bad CSV quote rejected");
    require(
        std::string(output_header()) ==
            "sample_sequence,crop_update_sequence,reseeded,reset,branch,intent_x,intent_y,intent_width,intent_height,"
            "raw_target_x,raw_target_y,raw_target_width,raw_target_height,target_x,target_y,target_width,target_height,"
            "current_x,current_y,current_width,current_height",
        "fixed metrics replay contract");
    const auto rows = read(good);
    require(rows.front().source.width == 16 && rows[250].source.width == 0, "no source-size row filtering");
    require(rows[1].presenter.pose_anchor.body.head.x == 12.25f && rows[1].presenter.body_estimate.scale_px == 140.25 &&
                rows[1].presenter.motion.velocity_x == 123.25f,
            "other recorded v2 fields reconstructed");
}

void legacy_schemas_are_free_only_and_v5_records_long_dropout() {
    const auto session = make_session(false, false);
    for (const unsigned version : {3, 4}) {
        std::istringstream source(session.v5);
        std::string line;
        std::getline(source, line);
        std::string legacy = (version == 3 ? legacy_v3_header() : legacy_v4_header()) + "\n";
        while (std::getline(source, line)) {
            for (int n = 0; n < (version == 3 ? 10 : 1); ++n)
                line.erase(line.rfind(','));
            line[0] = static_cast<char>('0' + version);
            legacy += line + "\n";
        }
        std::istringstream v1(session.v1), older(legacy);
        const auto rows = read_session(v1, older, version);
        Replay free(Mode::Free);
        for (const auto& r : rows) {
            require(r.schema_version == version && !r.replay.steady.front_seen, "legacy schema has no facing flag");
            const auto result = free.update(r);
            require(equal(result.current, r.recorded_current) && equal(result.target, r.recorded_target),
                    "legacy free replay follows all recorded inputs");
        }
        Replay one(Mode::OneStep);
        rejects([&] { one.update(rows.front()); }, "legacy onestep must be rejected");
    }
    const auto modern = read(session);
    require(modern[300].schema_version == 5 && modern[312].replay.steady.front_seen &&
                modern[312].presenter.pose_anchor.body.facing == PoseFacing::Right,
            "v5 parses the pre-update facing flag on a turned row");
    bool saw_full_hold = false, saw_expired = false;
    for (const auto& r : modern) {
        const auto& s = r.replay.steady;
        saw_full_hold |= s.since > 9 && s.weight == 1;
        saw_expired |= s.since > 11 && s.has_offsets && s.weight == 0 && !s.has_held;
    }
    require(saw_full_hold && saw_expired, "in-memory session exercises full hold and expiry past ten seconds");
}

void free_settings_overrides_and_errors() {
    const auto session = make_session(false, false);
    const auto rows = read(session);
    const auto render = [](Replay& replay, const Input& row) {
        std::ostringstream out;
        write_result(out, replay.update(row));
        return out.str();
    };
    for (int mask = 0; mask < 8; ++mask) {
        SettingsOverrides overrides;
        if (mask & 1)
            require(overrides.parse("--framing-preset", "Tight"), "parse preset override");
        if (mask & 2)
            require(overrides.parse("--max-zoom", "3.2"), "parse zoom override");
        if (mask & 4)
            require(overrides.parse("--tracking-speed", "0.62"), "parse speed override");
        Replay overridden(Mode::Free, overrides), recorded(Mode::Free), plain(Mode::Free);
        for (const auto& row : rows) {
            auto changed = row;
            if (mask & 1)
                changed.replay.framing_preset = FramingPreset::Tight;
            if (mask & 2)
                changed.replay.max_zoom = 3.2;
            if (mask & 4)
                changed.replay.tracking_speed = .62;
            const auto actual = render(overridden, row);
            require(actual == render(recorded, changed), "overrides equal recorded settings on every row");
            if (mask == 0)
                require(actual == render(plain, row), "no override preserves serialized output");
        }
        if (mask)
            rejects([&] { Replay one(Mode::OneStep, overrides); }, "each override is rejected in onestep");
    }
    for (const auto& name : {"Headroom", "Tight", "Balanced", "FullBody"}) {
        SettingsOverrides option;
        require(option.parse("--framing-preset", name), "all four preset names accepted");
        rejects([&] { option.parse("--framing-preset", name); }, "duplicate preset rejected");
    }
    for (const auto& name : {"tight", "", "Unknown"})
        rejects([&] { SettingsOverrides{}.parse("--framing-preset", name); }, "unknown preset rejected");
    for (const auto& option : {"--max-zoom", "--tracking-speed"}) {
        for (const auto& value : {"nan", "inf", "-inf", "1e999", "", "3.2junk"})
            rejects([&] { SettingsOverrides{}.parse(option, value); }, "bad numeric override rejected");
        SettingsOverrides duplicate;
        duplicate.parse(option, "3.2");
        rejects([&] { duplicate.parse(option, "2"); }, "duplicate number rejected");
        SettingsOverrides nonfinite;
        if (std::string(option) == "--max-zoom")
            nonfinite.max_zoom = std::numeric_limits<double>::infinity();
        else
            nonfinite.tracking_speed = std::numeric_limits<double>::quiet_NaN();
        rejects([&] { Replay bad(Mode::Free, nonfinite); }, "programmatic nonfinite override rejected");
    }
    SettingsOverrides limits;
    limits.max_zoom = -2;
    limits.tracking_speed = 12;
    Replay overridden(Mode::Free, limits), recorded(Mode::Free);
    for (auto row : rows) {
        const auto actual = render(overridden, row);
        row.replay.max_zoom = -2;
        row.replay.tracking_speed = 12;
        require(actual == render(recorded, row), "overrides use normal settings sanitization");
    }
}

} // namespace

int main() {
    try {
        free_settings_overrides_and_errors();
        verify_session(make_session(false, false), true);
        verify_session(make_session(true, false), false);
        verify_session(make_session(true, true), true);
        pairing_errors_are_rejected();
        legacy_schemas_are_free_only_and_v5_records_long_dropout();
        std::cout << "composition_replay_tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "composition_replay_tests failed: " << error.what() << '\n';
        return 1;
    }
}
