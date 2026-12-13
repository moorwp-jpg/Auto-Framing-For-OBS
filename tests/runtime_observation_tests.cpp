#include "build_metadata.hpp"
#include "runtime_observation.hpp"
#include "../tools/composition_replay/replay.hpp"
#include "../tools/identity_replay/replay.hpp"
#include <cstring>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

using namespace autoframing;

#if defined(__SANITIZE_THREAD__)
#define OBS_AUTO_FRAMING_TEST_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define OBS_AUTO_FRAMING_TEST_TSAN 1
#else
#define OBS_AUTO_FRAMING_TEST_TSAN 0
#endif
#else
#define OBS_AUTO_FRAMING_TEST_TSAN 0
#endif

#if !OBS_AUTO_FRAMING_TEST_TSAN
thread_local bool track_current_thread_allocations = false;
thread_local size_t current_thread_allocations = 0;

void* operator new(std::size_t size) {
    if (track_current_thread_allocations)
        ++current_thread_allocations;
    if (void* allocation = std::malloc(size))
        return allocation;
    throw std::bad_alloc();
}

void* operator new[](std::size_t size) {
    if (track_current_thread_allocations)
        ++current_thread_allocations;
    if (void* allocation = std::malloc(size))
        return allocation;
    throw std::bad_alloc();
}

void operator delete(void* allocation) noexcept { std::free(allocation); }
void operator delete[](void* allocation) noexcept { std::free(allocation); }
void operator delete(void* allocation, std::size_t) noexcept { std::free(allocation); }
void operator delete[](void* allocation, std::size_t) noexcept { std::free(allocation); }
#endif

namespace autoframing {
struct RuntimeObservationTestAccess {
    static void lock_queue(RuntimeObservation& observation) { observation.queue_mutex_.lock(); }
    static void unlock_queue(RuntimeObservation& observation) { observation.queue_mutex_.unlock(); }
    static void begin_source_update(RuntimeObservation& observation) {
        observation.source_snapshot_version_.fetch_add(1, std::memory_order_acq_rel);
    }
    static void end_source_update(RuntimeObservation& observation) {
        observation.source_snapshot_version_.fetch_add(1, std::memory_order_release);
    }
};
} // namespace autoframing

namespace {

void require(bool condition, const std::string& message) {
    if (!condition)
        throw std::runtime_error(message);
}

struct SinkState {
    std::mutex mutex;
    std::condition_variable cv;
    std::string text;
    std::string completion;
    size_t writes = 0;
    size_t data_writes = 0;
    size_t successful_data_writes = 0;
    bool block_data = false;
    bool data_write_started = false;
    bool release_data = false;
    size_t fail_data_write_number = 0;
    bool fail_flush = false;
    bool fail_close = false;
    bool fail_completion = false;
    bool fail_canonical = false;
    bool throw_data_write = false;
    bool throw_unknown_data_write = false;
    bool throw_flush = false;
    bool throw_close = false;
    bool throw_completion = false;
    bool throw_canonical = false;
    bool close_called = false;
    bool completion_published = false;
    bool canonical_published = false;
    size_t live_sinks = 0;
    size_t constructed_sinks = 0;
    size_t destroyed_sinks = 0;
    size_t maximum_live_sinks = 0;
};

class ControlledSink final : public RuntimeObservationSink {
  public:
    explicit ControlledSink(std::shared_ptr<SinkState> state) : state_(std::move(state)) {
        std::lock_guard<std::mutex> lock(state_->mutex);
        ++state_->live_sinks;
        ++state_->constructed_sinks;
        state_->maximum_live_sinks = std::max(state_->maximum_live_sinks, state_->live_sinks);
    }

    ~ControlledSink() override {
        std::lock_guard<std::mutex> lock(state_->mutex);
        --state_->live_sinks;
        ++state_->destroyed_sinks;
    }

    bool write(const std::string& text) override {
        std::unique_lock<std::mutex> lock(state_->mutex);
        ++state_->writes;
        if (state_->writes > 1) {
            ++state_->data_writes;
            state_->data_write_started = true;
            state_->cv.notify_all();
            state_->cv.wait(lock, [this] { return !state_->block_data || state_->release_data; });
            if (state_->throw_data_write)
                throw std::runtime_error("synthetic data write exception");
            if (state_->throw_unknown_data_write)
                throw 7;
            if (state_->fail_data_write_number == state_->data_writes)
                return false;
            ++state_->successful_data_writes;
            state_->cv.notify_all();
        }
        state_->text += text;
        return true;
    }
    bool flush() override {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->throw_flush)
            throw std::runtime_error("synthetic flush exception");
        return !state_->fail_flush;
    }
    bool close_data() override {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->throw_close)
            throw std::runtime_error("synthetic close exception");
        state_->close_called = true;
        return !state_->fail_close;
    }
    bool publish_completion(const std::string& text) override {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->throw_completion)
            throw std::runtime_error("synthetic completion exception");
        if (state_->fail_completion)
            return false;
        state_->completion = text;
        state_->completion_published = true;
        return true;
    }
    bool publish_canonical() override {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->throw_canonical)
            throw std::runtime_error("synthetic canonical exception");
        if (state_->fail_canonical)
            return false;
        state_->canonical_published = true;
        return true;
    }

  private:
    std::shared_ptr<SinkState> state_;
};

RuntimeObservationSinkFactory controlled_factory(const std::shared_ptr<SinkState>& state) {
    return [state](const RuntimeObservationConfig&, std::string& session_id, std::string&) {
        session_id = "session,\"quoted\"";
        return std::make_unique<ControlledSink>(state);
    };
}

RuntimeObservationConfig enabled_config(size_t capacity = runtime_observation_min_queue_capacity) {
    RuntimeObservationConfig config;
    config.enabled = true;
    config.output_directory = "unused";
    config.queue_capacity = capacity;
    return config;
}

RuntimeObservationSample sample(uint64_t timestamp = 100) {
    RuntimeObservationSample value;
    value.observation_timestamp_ns = timestamp;
    value.source_frame = {true, 50, 1, 0};
    value.pipeline_generation = 7;
    value.source_width = 1920;
    value.source_height = 1080;
    value.detector_interval_configured_ms = 150;
    value.detector_interval_effective_ms = 150;
    set_runtime_observation_text(value.tracker_state, "detecting");
    set_runtime_observation_text(value.subject_lock_mode, "auto_lock_first_subject");
    set_runtime_observation_text(value.reacquisition_state, "Stable");
    set_runtime_observation_text(value.reacquisition_reason, "stable, \"tracking\"");
    set_runtime_observation_text(value.pose_state, "inactive");
    set_runtime_observation_text(value.pose_reason, "pose disabled");
    set_runtime_observation_text(value.pose_anchor_method, "track box fallback");
    value.current_crop = {0, 0, 1920, 1080};
    value.target_crop = value.current_crop;
    value.active_track_ids = make_runtime_observation_id_list({3, 1, 3, 2});
    return value;
}

void missing_and_non_private_configuration_are_disabled() {
    RuntimeObservationConfig config = resolve_runtime_observation_config(true, nullptr, nullptr);
    require(!config.enabled && config.warning.empty(), "missing output configuration is silently disabled");
    config = resolve_runtime_observation_config(true, "", "64");
    require(!config.enabled, "empty output configuration is disabled");
    config = resolve_runtime_observation_config(plugin_is_private_dev_lab_build("Preview", "public"), "out", "64");
    require(!config.enabled && config.warning.find("Private Dev Lab") != std::string::npos,
            "non-private build metadata cannot enable observation");

    RuntimeObservationSample supplied = sample(1234);
    const std::string before = serialize_runtime_observation_sample("disabled", 1, supplied, {});
    require(!submit_runtime_observation_sample(nullptr, supplied), "disabled submission is a true no-op");
    require(serialize_runtime_observation_sample("disabled", 1, supplied, {}) == before,
            "disabled submission does not alter supplied runtime or crop data");
}

void queue_capacity_parsing_is_strict_and_clamped() {
    RuntimeObservationConfig config = resolve_runtime_observation_config(true, "out", nullptr);
    require(config.enabled && config.queue_capacity == 512, "default capacity is finite");
    config = resolve_runtime_observation_config(true, "out", "1");
    require(config.enabled && config.queue_capacity == 32, "small capacity is clamped");
    config = resolve_runtime_observation_config(true, "out", "999999");
    require(config.enabled && config.queue_capacity == 4096, "large capacity is clamped");
    config = resolve_runtime_observation_config(true, "out", "12x");
    require(!config.enabled && config.warning.find("must be an integer") != std::string::npos,
            "malformed capacity disables observation");
}

void id_lists_are_sorted_unique_and_bounded() {
    std::vector<int> ids;
    for (int id = 70; id >= 1; --id)
        ids.push_back(id);
    ids.push_back(1);
    const RuntimeObservationIdList list = make_runtime_observation_id_list(ids);
    require(list.count == 64 && list.truncated, "ID list is fixed at 64 entries");
    require(list.values.front() == 1 && list.values.back() == 64, "lowest unique IDs are retained in order");
}

void queued_samples_use_fixed_bounded_storage() {
    require(std::is_trivially_copyable_v<RuntimeObservationSample>, "queued samples have no allocation-owning fields");
    RuntimeObservationText text;
    const bool accepted = set_runtime_observation_text(text, std::string(runtime_observation_max_text_bytes + 17, 'x'));
    require(!accepted && text.size == runtime_observation_max_text_bytes && text.truncated,
            "inline observation text has a deterministic fixed bound");
}

void serialization_is_deterministic_locale_independent_and_escaped() {
    RuntimeObservationCounters counters{1, 1, 0, 0};
    const std::string row = serialize_runtime_observation_sample("session,\"quoted\"", 1, sample(), counters);
    require(row.find("\"session,\"\"quoted\"\"\"") != std::string::npos, "session ID uses CSV quote escaping");
    require(row.find("\"stable, \"\"tracking\"\"\"") != std::string::npos, "reason uses CSV quote escaping");
    require(row.find(",1;2;3,0,") != std::string::npos, "ID list uses stable semicolon encoding");
    require(runtime_observation_csv_header().find("source_frame_timestamp_ns") != std::string::npos,
            "canonical header contains source alignment fields");
    std::ifstream fixture(RUNTIME_OBSERVATION_FIXTURE_PATH);
    std::string fixture_header;
    std::getline(fixture, fixture_header);
    require(fixture_header == runtime_observation_csv_header(), "tracked fixture header matches the C++ contract");
    std::ifstream completion_fixture(RUNTIME_OBSERVATION_COMPLETION_FIXTURE_PATH);
    std::string completion_header;
    std::getline(completion_fixture, completion_header);
    require(completion_header == runtime_observation_completion_header(),
            "tracked fixture completion header matches the C++ contract");
}

void source_frame_timestamps_record_regressions() {
    auto state = std::make_shared<SinkState>();
    std::string warning;
    auto observation = create_runtime_observation(enabled_config(), warning, {}, controlled_factory(state));
    require(observation != nullptr && warning.empty(), "controlled observation starts");
    observation->record_source_frame(1000);
    observation->record_source_frame(900);
    RuntimeObservationSourceFrame source;
    require(observation->try_source_frame_snapshot(source), "uncontended source timing snapshot succeeds once");
    require(source.available && source.sequence == 2 && source.timestamp_ns == 900 && source.discontinuity_count == 1,
            "source timestamp regression is counted without rewriting timestamp semantics");
    observation->shutdown();
}

void writer_preserves_sample_order_and_counter_sequence() {
    auto state = std::make_shared<SinkState>();
    std::string warning;
    auto observation = create_runtime_observation(enabled_config(), warning, {}, controlled_factory(state));
    require(observation->try_submit(sample(100)), "first ordered sample queues");
    require(observation->try_submit(sample(200)), "second ordered sample queues");
    observation->shutdown();
    std::lock_guard<std::mutex> lock(state->mutex);
    const size_t first = state->text.find(",1,100,");
    const size_t second = state->text.find(",2,200,");
    require(first != std::string::npos && second != std::string::npos && first < second,
            "writer preserves accepted sample ordering and contiguous sequences");
    require(state->text.find(",2,2,0,0\n", second) != std::string::npos,
            "final row records cumulative enqueue/write/drop/error counters");
    require(state->completion_published && state->canonical_published,
            "clean shutdown publishes completion before the canonical observation");
    require(state->completion.find(runtime_observation_completion_header() + "\n") == 0,
            "completion proof uses the versioned header");
    require(state->completion.find("1,session,\"quoted\",2,2,0,0,2") == std::string::npos,
            "completion proof remains strict CSV when the session ID requires escaping");
    require(state->completion.find("1,\"session,\"\"quoted\"\"\",2,2,0,0,2\n") != std::string::npos,
            "completion proof binds session, final counters, and final sequence");
}

void repeated_observer_lifecycles_release_writer_owned_sinks() {
    constexpr size_t warmup_cycles = 8;
    constexpr size_t measured_cycles = 64;
    constexpr size_t total_cycles = warmup_cycles + measured_cycles;
    constexpr std::array<size_t, 4> sample_cycles{8, 24, 48, 72};

    auto state = std::make_shared<SinkState>();
    std::array<size_t, sample_cycles.size()> live_sink_samples{};
    size_t next_sample = 0;
    for (size_t cycle = 1; cycle <= total_cycles; ++cycle) {
        std::string warning;
        {
            auto observation = create_runtime_observation(enabled_config(), warning, {}, controlled_factory(state));
            require(observation != nullptr && warning.empty(), "repeated observer lifecycle starts cleanly");
            require(observation->try_submit(sample(1000 + cycle)), "repeated observer lifecycle accepts one sample");
            observation->shutdown();
        }

        std::lock_guard<std::mutex> lock(state->mutex);
        require(state->live_sinks == 0, "completed observer lifecycle retains no sink");
        require(state->constructed_sinks == cycle && state->destroyed_sinks == cycle,
                "each completed observer lifecycle releases its sink exactly once");
        if (next_sample < sample_cycles.size() && cycle == sample_cycles[next_sample]) {
            live_sink_samples[next_sample] = state->live_sinks;
            ++next_sample;
        }
    }

    require(next_sample == sample_cycles.size(), "all post-warm-up plateau samples are collected");
    require(std::all_of(live_sink_samples.begin(), live_sink_samples.end(), [](size_t value) { return value == 0; }),
            "all post-warm-up observer lifecycle samples plateau at zero live sinks");
    std::lock_guard<std::mutex> lock(state->mutex);
    require(state->maximum_live_sinks == 1, "equivalent observer lifecycles never overlap retained sinks");
}

void copy_snapshot_marker(void* context, RuntimeObservationSample& sample) noexcept {
    auto* copies = static_cast<size_t*>(context);
    ++(*copies);
    sample.pipeline_generation = *copies;
}

void contended_snapshot_sources_drop_whole_samples_without_waiting() {
    auto state = std::make_shared<SinkState>();
    std::string warning;
    auto observation = create_runtime_observation(enabled_config(), warning, {}, controlled_factory(state));
    std::array<std::mutex, 4> snapshot_mutexes;

    for (size_t contended = 0; contended < snapshot_mutexes.size(); ++contended) {
        std::mutex control_mutex;
        std::condition_variable control_cv;
        bool locked = false;
        bool release = false;
        std::thread holder([&] {
            std::unique_lock<std::mutex> snapshot_lock(snapshot_mutexes[contended]);
            {
                std::lock_guard<std::mutex> control_lock(control_mutex);
                locked = true;
            }
            control_cv.notify_one();
            std::unique_lock<std::mutex> control_lock(control_mutex);
            control_cv.wait(control_lock, [&] { return release; });
        });
        {
            std::unique_lock<std::mutex> control_lock(control_mutex);
            control_cv.wait(control_lock, [&] { return locked; });
        }

        size_t copies = 0;
        RuntimeObservationSample supplied = sample();
        std::array<RuntimeObservationSnapshotSource, 4> sources{};
        for (size_t index = 0; index < sources.size(); ++index)
            sources[index] = {&snapshot_mutexes[index], &copies, copy_snapshot_marker};
        const uint64_t drops_before = observation->counters().dropped;
        require(!try_collect_runtime_observation_snapshots(observation.get(), supplied, sources.data(), sources.size()),
                "a contended callback snapshot returns before the owner releases its mutex");
        require(observation->counters().dropped == drops_before + 1,
                "snapshot contention counts exactly one complete-sample drop");
        require(observation->counters().enqueued == 0, "a partially collected snapshot is never queued");

        {
            std::lock_guard<std::mutex> control_lock(control_mutex);
            release = true;
        }
        control_cv.notify_one();
        holder.join();
    }
    observation->shutdown();
}

void callback_facing_snapshot_and_submission_do_not_allocate() {
    auto state = std::make_shared<SinkState>();
    std::string warning;
    auto observation = create_runtime_observation(enabled_config(), warning, {}, controlled_factory(state));
    observation->record_source_frame(42);
    RuntimeObservationSample supplied = sample();
    std::mutex snapshot_mutex;
    size_t copies = 0;
    const RuntimeObservationSnapshotSource source{&snapshot_mutex, &copies, copy_snapshot_marker};

#if !OBS_AUTO_FRAMING_TEST_TSAN
    current_thread_allocations = 0;
    track_current_thread_allocations = true;
#endif
    const bool began = try_begin_runtime_observation_sample(observation.get(), supplied);
    const bool collected = began && try_collect_runtime_observation_snapshots(observation.get(), supplied, &source, 1);
    const bool submitted = collected && observation->try_submit(supplied);
#if !OBS_AUTO_FRAMING_TEST_TSAN
    track_current_thread_allocations = false;
#endif

    require(began && collected && submitted, "uncontended callback-facing observation path accepts one sample");
#if !OBS_AUTO_FRAMING_TEST_TSAN
    require(current_thread_allocations == 0,
            "source snapshot, owner snapshots, and queue submission allocate no callback-thread storage");
#else
    std::cout << "allocation count not checked under ThreadSanitizer\n";
#endif
    observation->shutdown();
}

void source_and_queue_contention_drop_without_waiting() {
    auto state = std::make_shared<SinkState>();
    std::string warning;
    auto observation = create_runtime_observation(enabled_config(), warning, {}, controlled_factory(state));

    RuntimeObservationTestAccess::begin_source_update(*observation);
    RuntimeObservationSample supplied = sample();
    const uint64_t source_drops_before = observation->counters().dropped;
    require(!try_begin_runtime_observation_sample(observation.get(), supplied),
            "source-frame snapshot abandons an in-progress atomic publication without spinning");
    require(observation->counters().dropped == source_drops_before + 1,
            "source-frame publication contention drops one complete sample");
    RuntimeObservationTestAccess::end_source_update(*observation);

    std::mutex control_mutex;
    std::condition_variable control_cv;
    bool queue_locked = false;
    bool release_queue = false;
    std::thread holder([&] {
        RuntimeObservationTestAccess::lock_queue(*observation);
        {
            std::lock_guard<std::mutex> lock(control_mutex);
            queue_locked = true;
        }
        control_cv.notify_one();
        std::unique_lock<std::mutex> lock(control_mutex);
        control_cv.wait(lock, [&] { return release_queue; });
        RuntimeObservationTestAccess::unlock_queue(*observation);
    });
    {
        std::unique_lock<std::mutex> lock(control_mutex);
        control_cv.wait(lock, [&] { return queue_locked; });
    }
    const uint64_t drops_before = observation->counters().dropped;
    require(!observation->try_submit(sample()), "queue contention rejects the new sample before lock release");
    require(observation->counters().dropped == drops_before + 1,
            "queue contention increments exactly one drop counter");
    {
        std::lock_guard<std::mutex> lock(control_mutex);
        release_queue = true;
    }
    control_cv.notify_one();
    holder.join();
    observation->shutdown();
}

void full_queue_drops_new_samples_without_waiting() {
    auto state = std::make_shared<SinkState>();
    state->block_data = true;
    std::string warning;
    auto observation = create_runtime_observation(enabled_config(), warning, {}, controlled_factory(state));
    require(observation->try_submit(sample()), "first sample queues");
    {
        std::unique_lock<std::mutex> lock(state->mutex);
        state->cv.wait(lock, [&] { return state->data_write_started; });
    }
    size_t rejected = 0;
    for (size_t index = 0; index < 96; ++index) {
        if (!observation->try_submit(sample(101 + index)))
            ++rejected;
    }
    require(rejected > 0 && observation->counters().dropped == rejected,
            "full queue deterministically drops new samples");
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->release_data = true;
    }
    state->cv.notify_all();
    observation->shutdown();
    const RuntimeObservationCounters counters = observation->counters();
    require(counters.written == counters.enqueued, "shutdown drains the bounded accepted queue");
    std::lock_guard<std::mutex> lock(state->mutex);
    require(state->canonical_published, "a clean bounded drain publishes the canonical observation");
}

void data_write_failure_after_a_successful_batch_cannot_publish_canonical_output() {
    auto state = std::make_shared<SinkState>();
    state->block_data = true;
    bool reported = false;
    std::mutex report_mutex;
    std::condition_variable report_cv;
    std::string warning;
    auto observation = create_runtime_observation(
        enabled_config(), warning,
        [&](const std::string&) {
            std::lock_guard<std::mutex> lock(report_mutex);
            reported = true;
            report_cv.notify_all();
        },
        controlled_factory(state));
    require(observation->try_submit(sample()), "first sample queues before the injected later write failure");
    {
        std::unique_lock<std::mutex> lock(state->mutex);
        state->cv.wait(lock, [&] { return state->data_write_started; });
        state->fail_data_write_number = 2;
    }
    require(observation->try_submit(sample(200)), "second sample queues for the injected write failure");
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->release_data = true;
        state->block_data = false;
    }
    state->cv.notify_all();
    {
        std::unique_lock<std::mutex> lock(report_mutex);
        report_cv.wait(lock, [&] { return reported; });
    }
    require(observation->counters().errors == 1, "write failure increments the error counter");
    require(!observation->try_submit(sample(200)), "write failure disables further observation");
    observation->shutdown();
    std::lock_guard<std::mutex> lock(state->mutex);
    require(state->successful_data_writes == 1, "the write failure occurs after one complete successful batch");
    require(!state->completion_published && !state->canonical_published,
            "a data-write failure leaves no acceptable canonical pair");
}

void finalization_failures_cannot_publish_an_acceptable_canonical_pair() {
    enum class Failure { Flush, Close, Completion, Canonical };
    for (const Failure failure : {Failure::Flush, Failure::Close, Failure::Completion, Failure::Canonical}) {
        auto state = std::make_shared<SinkState>();
        state->fail_flush = failure == Failure::Flush;
        state->fail_close = failure == Failure::Close;
        state->fail_completion = failure == Failure::Completion;
        state->fail_canonical = failure == Failure::Canonical;
        std::string warning;
        auto observation = create_runtime_observation(enabled_config(), warning, {}, controlled_factory(state));
        require(observation->try_submit(sample()), "sample queues before injected finalization failure");
        observation->shutdown();
        require(observation->counters().errors == 1, "each finalization failure increments the error counter once");
        std::lock_guard<std::mutex> lock(state->mutex);
        require(!state->canonical_published, "flush/close/completion/canonical failure never publishes canonical data");
        if (failure == Failure::Canonical)
            require(state->completion_published, "canonical rename failure may retain only an orphan completion proof");
        else if (failure == Failure::Completion)
            require(!state->completion_published, "completion publication failure leaves no completion proof");
    }
}

void throwing_writer_stages_are_contained_and_fail_closed() {
    enum class Failure { DataWrite, UnknownDataWrite, Flush, Close, Completion, Canonical };
    for (const Failure failure : {Failure::DataWrite, Failure::UnknownDataWrite, Failure::Flush, Failure::Close,
                                  Failure::Completion, Failure::Canonical}) {
        auto state = std::make_shared<SinkState>();
        state->throw_data_write = failure == Failure::DataWrite;
        state->throw_unknown_data_write = failure == Failure::UnknownDataWrite;
        state->throw_flush = failure == Failure::Flush;
        state->throw_close = failure == Failure::Close;
        state->throw_completion = failure == Failure::Completion;
        state->throw_canonical = failure == Failure::Canonical;
        std::string warning;
        auto observation = create_runtime_observation(enabled_config(), warning, {}, controlled_factory(state));
        require(observation->try_submit(sample()), "sample queues before synthetic writer exception");
        observation->shutdown();
        require(!observation->active() && observation->counters().errors == 1,
                "each writer exception disables observation and counts one error");
        std::lock_guard<std::mutex> lock(state->mutex);
        require(!state->canonical_published, "writer exception never publishes canonical evidence");
    }
}

void throwing_reporters_are_contained_without_double_counting() {
    for (const bool unknown : {false, true}) {
        auto state = std::make_shared<SinkState>();
        state->throw_data_write = true;
        std::string warning;
        auto observation = create_runtime_observation(
            enabled_config(), warning,
            [unknown](const std::string&) {
                if (unknown)
                    throw 9;
                throw std::runtime_error("synthetic reporter exception");
            },
            controlled_factory(state));
        require(observation->try_submit(sample()), "sample queues before throwing reporter failure");
        observation->shutdown();
        require(!observation->active() && observation->counters().errors == 1,
                "throwing reporter neither escapes nor double-counts the writer fault");
    }
}

void filesystem_startup_is_unique_and_open_failure_is_safe() {
    const std::filesystem::path root =
        std::filesystem::current_path() /
        ("runtime-observation-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directory(root);
    RuntimeObservationConfig config = enabled_config();
    config.output_directory = root;
    std::string warning;
    auto first = create_runtime_observation(config, warning);
    auto second = create_runtime_observation(config, warning);
    require(first != nullptr && second != nullptr && first->session_id() != second->session_id(),
            "each filesystem observer uses a unique session directory");
    const std::filesystem::path first_session = root / first->session_id();
    require(std::filesystem::exists(first_session / runtime_observation_partial_filename),
            "an active filesystem observation is visible only as partial data");
    require(!std::filesystem::exists(first_session / runtime_observation_csv_filename) &&
                !std::filesystem::exists(first_session / runtime_observation_completion_filename),
            "canonical files are absent before clean shutdown");
    require(first->try_submit(sample()), "filesystem observation accepts one sample");
    require(second->try_submit(sample()), "second filesystem observation accepts one sample");
    first->shutdown();
    second->shutdown();
    require(std::filesystem::exists(first_session / runtime_observation_csv_filename) &&
                std::filesystem::exists(first_session / runtime_observation_completion_filename),
            "clean shutdown publishes exactly one canonical data/completion pair");
    require(!std::filesystem::exists(first_session / runtime_observation_partial_filename) &&
                !std::filesystem::exists(first_session / runtime_observation_completion_partial_filename),
            "clean publication consumes the partial artifacts");
    first.reset();
    second.reset();

    const std::filesystem::path regular_file = root / "not-a-directory";
    std::ofstream(regular_file) << "fixture";
    config.output_directory = regular_file;
    auto failed = create_runtime_observation(config, warning);
    require(failed == nullptr && !warning.empty(), "open failure leaves observation disabled with a warning");
    std::filesystem::remove_all(root);
}

struct PresenterSinkState {
    std::string v1;
    std::string sidecar;
    std::string completion;
    std::string fault;
    bool canonical = false;
    bool sidecar_canonical = false;
    size_t sidecar_writes = 0;
    bool enable_identity = false;
    bool identity_canonical = false;
    std::string identity_fault;
    std::string identity;
    std::vector<std::string> writes;
    std::vector<std::string> order;
};

class PresenterTestSink final : public RuntimeObservationSink {
  public:
    explicit PresenterTestSink(std::shared_ptr<PresenterSinkState> state) : state_(std::move(state)) {}
    bool write(const std::string& text) override {
        if (!state_->v1.empty())
            state_->writes.push_back("v1");
        state_->v1 += text;
        return true;
    }
    bool flush() override {
        state_->order.push_back("v1-flush");
        return true;
    }
    bool close_data() override {
        state_->order.push_back("v1-close");
        return true;
    }
    bool publish_completion(const std::string& text) override {
        state_->completion = text;
        state_->order.push_back("v1-proof");
        return true;
    }
    bool publish_canonical() override {
        state_->canonical = true;
        state_->order.push_back("v1-publish");
        return true;
    }
    bool presenter_sidecar_enabled() const noexcept override { return true; }
    bool open_presenter_sidecar() override { return state_->fault != "open"; }
    bool write_presenter_sidecar(const std::string& text) override {
        ++state_->sidecar_writes;
        if (state_->fault == "header" && state_->sidecar_writes == 1)
            return false;
        if (state_->fault == "write" && state_->sidecar_writes > 1)
            return false;
        if (state_->fault == "throw" && state_->sidecar_writes > 1)
            throw std::runtime_error("synthetic sidecar fault");
        if (!state_->sidecar.empty())
            state_->writes.push_back("v5");
        state_->sidecar += text;
        return true;
    }
    bool flush_presenter_sidecar() override {
        state_->order.push_back("sidecar-flush");
        return state_->fault != "flush";
    }
    bool close_presenter_sidecar() override {
        state_->order.push_back("sidecar-close");
        return state_->fault != "close";
    }
    bool publish_presenter_sidecar() override {
        state_->order.push_back("sidecar-publish");
        if (state_->fault == "rename")
            return false;
        state_->sidecar_canonical = true;
        return true;
    }

    bool identity_sidecar_enabled() const noexcept override { return state_->enable_identity; }
    bool open_identity_sidecar() override { return state_->identity_fault != "open"; }
    bool write_identity_sidecar(const std::string& text) override {
        if (!state_->identity.empty()) {
            state_->writes.push_back("identity");
            if (state_->identity_fault == "write")
                return false;
            if (state_->identity_fault == "throw")
                throw std::runtime_error("synthetic identity sidecar exception");
        }
        state_->identity += text;
        return true;
    }
    bool flush_identity_sidecar() override { return state_->identity_fault != "flush"; }
    bool close_identity_sidecar() override { return state_->identity_fault != "close"; }
    bool publish_identity_sidecar() override {
        state_->identity_canonical = state_->identity_fault != "publish";
        return state_->identity_canonical;
    }

  private:
    std::shared_ptr<PresenterSinkState> state_;
};

std::vector<std::string> presenter_lines(const std::string& text) {
    std::vector<std::string> result;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);)
        result.push_back(line);
    return result;
}

std::vector<std::string> presenter_columns(const std::string& text) {
    std::vector<std::string> result;
    std::istringstream in(text);
    for (std::string cell; std::getline(in, cell, ',');)
        result.push_back(cell);
    return result;
}

void presenter_sidecar_tests() {
    require(
        presenter_state_csv_header() ==
            "schema_version,session_id,sample_sequence,observation_timestamp_ns,subject_kind,track_id,subject_x,"
            "subject_y,subject_width,subject_height,touches_left,touches_top,touches_right,touches_bottom,motion_"
            "valid,velocity_x,velocity_y,velocity_width,velocity_height,pose_usable,anchor_confidence,anchor_head_"
            "x,anchor_head_y,anchor_head_top,anchor_shoulder_width,body_valid,person_confidence,head_visible,head_"
            "x,head_y,head_confidence,head_count,shoulders_visible,shoulders_x,shoulders_y,shoulders_confidence,"
            "shoulders_count,shoulder_width,hips_visible,hips_x,hips_y,hips_confidence,hips_count,hip_width,torso_"
            "length,knees_visible,knees_x,knees_y,knees_confidence,knees_count,ankles_visible,ankles_x,ankles_y,"
            "ankles_confidence,ankles_count,facing,facing_offset,posture,posture_measured,knee_drop,scale_valid,"
            "scale_px,scale_source,scale_age_ms,apparent_extent,"
            "replay_crop_update_sequence,replay_had_crop,replay_tick_seconds,replay_framing_preset,replay_min_zoom,"
            "replay_max_zoom,replay_dead_zone,replay_tracking_speed,replay_subject_x,replay_subject_y,replay_"
            "subject_width,replay_subject_height,replay_anchor_valid,replay_anchor_method,replay_anchor_x,replay_"
            "anchor_y,replay_anchor_head_top,replay_anchor_shoulder_width,replay_prev_current_x,replay_prev_"
            "current_y,replay_prev_current_width,replay_prev_current_height,replay_prev_target_x,replay_prev_"
            "target_y,replay_prev_target_width,replay_prev_target_height,"
            "replay_steady_has_key,replay_steady_key,replay_steady_has_offsets,replay_steady_offset_x,replay_steady_"
            "shoulder_ratio,replay_steady_weight,replay_steady_since,replay_steady_has_held,replay_steady_held_width,"
            "replay_steady_front_seen",
        "exact presenter sidecar header");
    std::cout << "RuntimeObservationSample sizeof: " << sizeof(RuntimeObservationSample) << '\n';
    for (const std::string fault : {"", "open", "header", "write", "flush", "close", "rename", "throw"}) {
        auto state = std::make_shared<PresenterSinkState>();
        state->fault = fault;
        size_t warnings = 0;
        std::string warning;
        auto observation = create_runtime_observation(
            enabled_config(), warning, [&](const std::string&) { ++warnings; },
            [state](const RuntimeObservationConfig&, std::string& id, std::string&) {
                id = "presenter-test";
                return std::make_unique<PresenterTestSink>(state);
            });
        require(observation != nullptr, "sidecar test observer created");
        for (uint64_t i = 1; i <= 3; ++i) {
            auto value = sample();
            value.observation_timestamp_ns = i * 1000;
            value.presenter_state.kind = PresenterSubjectKind::SingleTrack;
            value.presenter_state.track_id = 7;
            value.presenter_state.subject_box = {1, 2, 100, 200};
            value.presenter_state.pose_usable = true;
            value.presenter_state.pose_anchor.valid = true;
            value.presenter_state.pose_anchor.body.derived = true;
            size_t attempts = 0;
            while (!observation->try_submit(value) && ++attempts < 10000)
                std::this_thread::yield();
            require(attempts < 10000, "sidecar sample accepted");
        }
        observation->shutdown();
        const auto counters = observation->counters();
        require(counters.written == 3 && counters.errors == 0 && state->canonical && !state->completion.empty(),
                "sidecar failure leaves v1 complete, errors zero and proof published");
        if (fault.empty()) {
            require(warnings == 0 && state->sidecar_canonical, "clean sidecar published without warnings");
            const auto v1 = presenter_lines(state->v1), sidecar = presenter_lines(state->sidecar);
            require(v1.size() == sidecar.size() && sidecar.size() == 4, "sidecar row count matches v1");
            for (size_t i = 1; i < v1.size(); ++i) {
                const auto a = presenter_columns(v1[i]), b = presenter_columns(sidecar[i]);
                require(a[2] == b[2] && a[3] == b[3], "sidecar sequence and timestamp match v1");
                require(b.size() == 101 && b[0] == "5", "v5 sidecar schema and column count");
            }
            const std::vector<std::string> expected{"v1-flush",        "v1-close", "sidecar-flush", "sidecar-close",
                                                    "sidecar-publish", "v1-proof", "v1-publish"};
            require(state->order == expected,
                    "both streams close then sidecar rename precedes unchanged v1 proof/publish");
        } else {
            require(warnings == 1 && !state->sidecar_canonical, "sidecar fault warns once and disables only sidecar");
        }
    }
    auto a = sample(), b = a;
    b.presenter_state.kind = PresenterSubjectKind::Group;
    b.presenter_state.edges = {true, true, true, true};
    b.presenter_state.motion = {true, 10, 20, 30, 40};
    b.presenter_state.body_estimate = {PresenterPosture::Crouched,  true, .2, true, 100,
                                       PresenterScaleSource::Torso, 250,  2};

    b.presenter_state.pose_anchor.body.derived = true;
    b.presenter_state.pose_anchor.body.head.x = std::numeric_limits<float>::quiet_NaN();
    const RuntimeObservationCounters counters{4, 4, 0, 0};
    require(serialize_runtime_observation_sample("same", 4, a, counters) ==
                serialize_runtime_observation_sample("same", 4, b, counters),
            "v1 row byte-identical regardless of presenter fields");
    b.presenter_state.kind = PresenterSubjectKind::SingleTrack;
    b.presenter_state.subject_box = {1, 2, 100, 200};
    b.presenter_state.pose_usable = true;
    b.presenter_state.pose_anchor.valid = true;
    b.presenter_state.pose_anchor.confidence = std::numeric_limits<float>::infinity();
    const auto text = serialize_presenter_state_sample("finite", 4, b);
    const auto cells = presenter_columns(text);
    require(cells.front() == "5", "presenter sidecar schema version");
    for (size_t i = 0; i < cells.size(); ++i) {
        if (i == 1 || i == 4 || i == 55 || i == 57 || i == 62 || i == 68 || i == 78)
            continue;
        require(std::isfinite(std::stod(cells[i])), "all sidecar numbers finite");
    }
    const auto root =
        std::filesystem::current_path() /
        ("presenter-sidecar-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    auto config = enabled_config();
    config.output_directory = root;
    std::string warning;
    auto observation = create_runtime_observation(config, warning);
    require(observation != nullptr, "filesystem sidecar observer created");
    const auto directory = root / observation->session_id();
    require(observation->try_submit(sample()), "filesystem sidecar accepts sample");
    observation->shutdown();
    require(std::filesystem::exists(directory / presenter_state_csv_filename) &&
                !std::filesystem::exists(directory / presenter_state_partial_filename),
            "filesystem sidecar canonical rename");
    std::ifstream file(directory / presenter_state_csv_filename);
    std::string header;
    std::getline(file, header);
    require(header == presenter_state_csv_header(), "filesystem sidecar exact header");
    file.close();
    observation.reset();
    std::filesystem::remove_all(root);
}

template <typename T> bool replay_same_bits(T a, T b) { return std::memcmp(&a, &b, sizeof(T)) == 0; }

RuntimeObservationSample identity_sample() {
    auto sample_value = sample();
    sample_value.observation_timestamp_ns = 42157358967321543ULL;
    auto& identity = sample_value.identity;
    auto& call = identity.call;
    call.sequence = 985432368912ULL;
    call.kind = RuntimeObservationCallKind::Update;
    call.tracking_mode = TrackingMode::Group;
    call.lock_mode = SubjectLockMode::Manual;
    call.reset_count = 7;
    call.lock_external_change_count = 9;
    call.now_ns = sample_value.observation_timestamp_ns;
    call.capture_ns = call.now_ns - 1420873921;
    call.auto_release_ms = 3401;
    size_t index = 1;
    visit_identity_config(call.config, [&](const char*, auto& value) {
        using Value = std::decay_t<decltype(value)>;
        value = static_cast<Value>(static_cast<float>(index++ * 19) / 7.0f);
    });
    const Rect box{-0.0f, 11.0f / 13.0f, 150.0f / 17.0f, 923.0f / 5.0f};
    std::vector<Detection> detections;
    for (size_t i = 0; i < call.detections.values.size(); ++i)
        detections.push_back({box, static_cast<float>(19 + i) / 73.0f, static_cast<int>(i)});
    call.detections.capture(detections);
    identity.previous_call = call;
    --identity.previous_call.sequence;
    identity.previous_call.tracking_mode = TrackingMode::Presenter;
    identity.previous_call.lock_mode = SubjectLockMode::AutoLockFirstSubject;
    --identity.previous_call.reset_count;
    --identity.previous_call.lock_external_change_count;
    --identity.previous_call.now_ns;
    --identity.previous_call.capture_ns;
    --identity.previous_call.auto_release_ms;
    identity.previous_call.config.match_thresh = 5.0f / 19.0f;
    detections.push_back(detections.front());
    identity.previous_call.detections.capture(detections);

    std::vector<PersonTrack> tracks;
    for (size_t i = 0; i < identity.tracks.values.size(); ++i) {
        const auto state = static_cast<TrackState>(i % 3);
        tracks.push_back({static_cast<int>(i + 41), box, static_cast<float>(i + 12) / 29.0f, call.now_ns - i,
                          static_cast<uint32_t>(i + 3), i % 2 == 0, static_cast<uint32_t>(i + 31), i % 2 != 0, state});
    }
    tracks.push_back(tracks.front());
    identity.tracks.capture(tracks);
    identity.pre_lock = capture_runtime_observation_lock({{9, 7}, true, 22, true, call.now_ns - 500});
    identity.lock = capture_runtime_observation_lock({{3, 16}, true, 17, true, call.now_ns - 550});
    identity.allow_new_tracks = false;
    append_runtime_observation_identity_id(identity.option_locked_ids, 9);
    append_runtime_observation_identity_id(identity.option_locked_ids, 7);
    for (int id = 90; id > 25; --id)
        append_runtime_observation_identity_id(identity.returned_ids, id);
    identity.released = true;
    append_runtime_observation_identity_id(identity.released_ids, 77);
    identity.release_lost_ms = 3810;
    identity.diagnostics = {2, 3, 4, 5, true, 6, true, true};
    identity.presenter_track_id = 73;
    return sample_value;
}

void identity_round_trip() {
    using namespace autoframing::identity_replay;
    require(identity_state_csv_header() ==
                "schema_version,session_id,sample_sequence,observation_timestamp_ns,"
                "tracking_algorithm,tracking_mode,subject_lock_mode,tracker_reset_count,lock_external_change_count,"
                "pre_lock_ids,pre_lock_lost,pre_lock_lost_since_ns,pre_lock_suppressed,pre_lock_ignored,"
                "call_sequence,call_kind,call_now_ns,call_capture_ns,call_auto_release_ms,"
                "cfg_detector_candidate_floor,"
                "cfg_track_high_thresh,"
                "cfg_track_low_thresh,"
                "cfg_new_track_thresh,"
                "cfg_match_thresh,"
                "cfg_track_buffer_frames,"
                "cfg_active_track_low_confidence_floor,"
                "cfg_locked_track_low_confidence_floor,"
                "cfg_occlusion_hold_ms,"
                "cfg_locked_occlusion_hold_ms,"
                "cfg_occlusion_prediction_decay,"
                "cfg_prediction_drift_guard_ms,"
                "cfg_prediction_hold_ms,"
                "cfg_correction_position_gain,"
                "cfg_correction_velocity_gain,"
                "cfg_delayed_correction_position_gain,"
                "cfg_delayed_correction_velocity_gain,"
                "cfg_delayed_correction_ms,"
                "cfg_detection_result_latency_ms,"
                "cfg_large_residual_ratio,"
                "cfg_recently_lost_recovery_ms,"
                "cfg_locked_recently_lost_recovery_ms,"
                "call_detection_count,call_detections_truncated,call_detections,opt_allow_new_tracks,opt_locked_ids,"
                "track_count,tracks_truncated,tracks,returned_ids,lock_ids,lock_lost,lock_lost_since_ns,lock_"
                "suppressed,lock_ignored,"
                "lock_released,lock_released_ids,lock_release_lost_ms,diag_low_confidence_matched_updates,"
                "diag_active_low_confidence_matched_updates,diag_locked_low_confidence_matched_updates,diag_low_"
                "confidence_candidates,"
                "diag_occlusion_hold_active,diag_occlusion_hold_age_ms,diag_locked_subject_reacquired,"
                "diag_recently_lost_track_recovery_active,presenter_track_id,prev_call_sequence,prev_call_kind,"
                "prev_call_tracking_mode,prev_call_subject_lock_mode,prev_call_reset_count,prev_call_lock_external_"
                "change_count,"
                "prev_call_now_ns,prev_call_capture_ns,prev_call_auto_release_ms,"
                "prev_cfg_detector_candidate_floor,"
                "prev_cfg_track_high_thresh,"
                "prev_cfg_track_low_thresh,"
                "prev_cfg_new_track_thresh,"
                "prev_cfg_match_thresh,"
                "prev_cfg_track_buffer_frames,"
                "prev_cfg_active_track_low_confidence_floor,"
                "prev_cfg_locked_track_low_confidence_floor,"
                "prev_cfg_occlusion_hold_ms,"
                "prev_cfg_locked_occlusion_hold_ms,"
                "prev_cfg_occlusion_prediction_decay,"
                "prev_cfg_prediction_drift_guard_ms,"
                "prev_cfg_prediction_hold_ms,"
                "prev_cfg_correction_position_gain,"
                "prev_cfg_correction_velocity_gain,"
                "prev_cfg_delayed_correction_position_gain,"
                "prev_cfg_delayed_correction_velocity_gain,"
                "prev_cfg_delayed_correction_ms,"
                "prev_cfg_detection_result_latency_ms,"
                "prev_cfg_large_residual_ratio,"
                "prev_cfg_recently_lost_recovery_ms,"
                "prev_cfg_locked_recently_lost_recovery_ms,"
                "prev_call_detection_count,prev_call_detections_truncated,prev_call_detections",
            "exact identity CSV header");
    const auto original = identity_sample();
    const std::string id = "round, \"trip\"";
    const auto source = serialize_identity_state_sample(id, 413, original);
    std::istringstream csv(identity_state_csv_header() + "\n" + source + "\n");
    CsvReader reader(csv, identity_state_csv_header());
    require(reader.next() && reader.text("session_id") == id && reader.number<uint64_t>("sample_sequence") == 413,
            "identity CSV sequence and quoted session round trip");
    size_t nonfinite = 0;
    RuntimeObservationSample parsed;
    parsed.observation_timestamp_ns = reader.number<uint64_t>("observation_timestamp_ns");
    parsed.identity = read_identity(reader, nonfinite);
    require(nonfinite == 0 && same_call(original.identity.call, parsed.identity.call) &&
                same_call(original.identity.previous_call, parsed.identity.previous_call),
            "both call records preserve every numeric bit");
    require(parsed.identity.tracks.count == original.identity.tracks.count, "identity track count matches");
    for (size_t i = 0; i < parsed.identity.tracks.count; ++i)
        require(same_track(parsed.identity.tracks.values[i], original.identity.tracks.values[i]),
                "identity track values round trip bit for bit");
    require(original.identity.returned_ids.truncated && parsed.identity.tracks.truncated &&
                parsed.identity.previous_call.detections.truncated && !parsed.identity.call.detections.truncated,
            "full and truncated identity lists are declared");
    require(serialize_identity_state_sample(id, 413, parsed) == source, "all identity columns round trip");

    const RuntimeObservationSample empty;
    std::istringstream empty_csv(identity_state_csv_header() + "\n" + serialize_identity_state_sample(id, 1, empty));
    CsvReader empty_record(empty_csv, identity_state_csv_header());
    require(empty_record.next() && empty_record.text("prev_call_kind") == "none" &&
                empty_record.text("prev_call_tracking_mode").empty() &&
                empty_record.text("prev_cfg_match_thresh") == "0" && empty_record.text("call_detections").empty() &&
                empty_record.text("tracks").empty(),
            "empty lists and the initial previous call use canonical sentinels");
}

void identity_containment() {
    const RuntimeObservationSample clean = sample();
    auto observed = clean;
    observed.identity = identity_sample().identity;
    const RuntimeObservationCounters fixed{1, 1, 0, 0};
    require(serialize_runtime_observation_sample("sample", 1, clean, fixed) ==
                    serialize_runtime_observation_sample("sample", 1, observed, fixed) &&
                serialize_presenter_state_sample("sample", 1, clean) ==
                    serialize_presenter_state_sample("sample", 1, observed),
            "identity values leave v1 and v5 rows byte-identical");

    for (const std::string fault : {"", "open", "write", "flush", "close", "publish", "throw"}) {
        auto state = std::make_shared<PresenterSinkState>();
        state->enable_identity = true;
        state->identity_fault = fault;
        size_t warnings = 0;
        std::string warning;
        auto observation = create_runtime_observation(
            enabled_config(), warning, [&](const std::string&) { ++warnings; },
            [state](const RuntimeObservationConfig&, std::string& id, std::string&) {
                id = "sample";
                return std::make_unique<PresenterTestSink>(state);
            });
        require(observation != nullptr, "identity test observer created");
        size_t attempts = 0;
        while (!observation->try_submit(observed) && ++attempts < 10000)
            std::this_thread::yield();
        require(attempts < 10000, "identity sample accepted");
        observation->shutdown();
        const auto counts = observation->counters();
        const RuntimeObservationCounters written{1, 1, counts.dropped, 0};
        require(counts.errors == 0 && counts.written == 1 && state->canonical && state->sidecar_canonical,
                "identity failure leaves both existing streams complete");
        require(state->v1 == runtime_observation_csv_header() + "\n" +
                                 serialize_runtime_observation_sample("sample", 1, clean, written) + "\n" &&
                    state->sidecar == presenter_state_csv_header() + "\n" +
                                          serialize_presenter_state_sample("sample", 1, clean) + "\n",
                "identity failure cannot change v1 or v5 bytes");
        require(state->identity_canonical == fault.empty() && warnings == (fault.empty() ? 0u : 1u),
                "identity faults warn once and disable only identity publication");
        if (fault.empty()) {
            require(state->identity == identity_state_csv_header() + "\n" +
                                           serialize_identity_state_sample("sample", 1, observed) + "\n",
                    "identity writer publishes the expected paired row");
            require(state->writes == std::vector<std::string>{"v1", "v5", "identity"},
                    "the writer sends each batch in v1, v5, identity order");
        }
    }
}

void presenter_replay_values_round_trip_exactly() {
    using autoframing::composition_replay::CsvReader;
    const std::array<float, 5> awkward{.123456791f, 1.23456789e-20f, 1.2345678e20f, -0.0f, 876.543213f};
    const std::array<double, 4> doubles{1.2345678901234567, 1.234567890123456e-120, 1.234567890123456e120, -0.0};
    const std::array<const char*, 4> presets{"Tight", "Balanced", "Headroom", "FullBody"};
    const std::array<FramingPreset, 4> preset_values{FramingPreset::Tight, FramingPreset::Balanced,
                                                     FramingPreset::Headroom, FramingPreset::FullBody};
    const std::array<const char*, 5> methods{"FaceAndShoulders", "FaceOnly", "ShouldersEstimatedHead",
                                             "PoseBoxFallback", "TrackBoxFallback"};
    for (size_t trial = 0; trial < 20; ++trial) {
        RuntimeObservationSample s;
        auto& replay = s.crop_replay;
        replay.crop_update_sequence = UINT64_C(18446744073709551000) + trial;
        replay.had_crop = trial % 2 != 0;
        replay.tick_seconds = awkward[trial % awkward.size()];
        replay.framing_preset = preset_values[trial % 4];
        replay.min_zoom = doubles[trial % 4];
        replay.max_zoom = doubles[(trial + 1) % 4];
        replay.dead_zone = doubles[(trial + 2) % 4];
        replay.tracking_speed = doubles[(trial + 3) % 4];
        auto& p = s.presenter_state;
        p.pose_usable = false; // Exact anchor columns must survive unusable pose.
        p.pose_anchor.valid = trial % 2 == 0;
        p.pose_anchor.method = static_cast<PoseAnchorMethod>(trial % 5);
        std::vector<std::pair<std::string, float*>> values{
            {"replay_tick_seconds", &replay.tick_seconds},
            {"replay_subject_x", &p.subject_box.x},
            {"replay_subject_y", &p.subject_box.y},
            {"replay_subject_width", &p.subject_box.width},
            {"replay_subject_height", &p.subject_box.height},
            {"replay_anchor_x", &p.pose_anchor.anchor_x},
            {"replay_anchor_y", &p.pose_anchor.anchor_y},
            {"replay_anchor_head_top", &p.pose_anchor.estimated_head_top},
            {"replay_anchor_shoulder_width", &p.pose_anchor.shoulder_width},
            {"replay_prev_current_x", &replay.prev_current.x},
            {"replay_prev_current_y", &replay.prev_current.y},
            {"replay_prev_current_width", &replay.prev_current.width},
            {"replay_prev_current_height", &replay.prev_current.height},
            {"replay_prev_target_x", &replay.prev_target.x},
            {"replay_prev_target_y", &replay.prev_target.y},
            {"replay_prev_target_width", &replay.prev_target.width},
            {"replay_prev_target_height", &replay.prev_target.height}};
        for (size_t i = 0; i < values.size(); ++i)
            *values[i].second = awkward[(trial + i) % awkward.size()];
        std::istringstream text(presenter_state_csv_header() + "\n" +
                                serialize_presenter_state_sample("exact", 123456789, s) + "\n");
        CsvReader r(text, presenter_state_csv_header());
        require(r.next(), "exact replay writer row parses");
        for (const auto& value : values)
            require(replay_same_bits(r.number<float>(value.first), *value.second),
                    value.first + " bit-identical float");
        for (const auto& value :
             std::vector<std::pair<std::string, double>>{{"replay_min_zoom", replay.min_zoom},
                                                         {"replay_max_zoom", replay.max_zoom},
                                                         {"replay_dead_zone", replay.dead_zone},
                                                         {"replay_tracking_speed", replay.tracking_speed}})
            require(replay_same_bits(r.number<double>(value.first), value.second),
                    value.first + " bit-identical double");
        require(r.number<uint64_t>("replay_crop_update_sequence") == replay.crop_update_sequence &&
                    r.number<bool>("replay_had_crop") == replay.had_crop &&
                    r.number<bool>("replay_anchor_valid") == p.pose_anchor.valid,
                "replay integers and booleans round-trip");
        require(r.text("replay_framing_preset") == presets[trial % 4] &&
                    r.text("replay_anchor_method") == methods[trial % 5],
                "exact replay enum spellings");
    }
    RuntimeObservationSample nonfinite;
    nonfinite.crop_replay.tick_seconds = std::numeric_limits<float>::quiet_NaN();
    nonfinite.crop_replay.min_zoom = std::numeric_limits<double>::infinity();
    nonfinite.presenter_state.pose_anchor.anchor_x = std::numeric_limits<float>::infinity();
    std::istringstream text(presenter_state_csv_header() + "\n" +
                            serialize_presenter_state_sample("finite", 1, nonfinite) + "\n");
    CsvReader r(text, presenter_state_csv_header());
    require(r.next() && r.number<float>("replay_tick_seconds") == 0 && r.number<double>("replay_min_zoom") == 0 &&
                r.number<float>("replay_anchor_x") == 0,
            "replay nonfinite values use v2 finite-zero containment");
}

void steady_columns_round_trip_exactly() {
    using composition_replay::CsvReader;
    const std::array<double, 5> values{.12345678901234567, 1.234567890123456e-120, 1.234567890123456e120, -0.0,
                                       987654321.1234567};
    for (size_t trial = 0; trial < 10; ++trial) {
        RuntimeObservationSample sample;
        auto& s = sample.crop_replay.steady;
        s.has_key = trial % 2;
        s.has_offsets = trial % 3 != 0;
        s.has_held = trial % 4 != 0;
        s.front_seen = trial % 2 != 0;
        std::vector<std::pair<std::string, double*>> fields{{"replay_steady_key", &s.key},
                                                            {"replay_steady_offset_x", &s.offset_x},
                                                            {"replay_steady_shoulder_ratio", &s.shoulder_ratio},
                                                            {"replay_steady_weight", &s.weight},
                                                            {"replay_steady_since", &s.since},
                                                            {"replay_steady_held_width", &s.held_width}};
        for (size_t i = 0; i < fields.size(); ++i)
            *fields[i].second = values[(trial + i) % values.size()];
        std::istringstream in(presenter_state_csv_header() + "\n" +
                              serialize_presenter_state_sample("steady", 1, sample) + "\n");
        CsvReader reader(in, presenter_state_csv_header());
        require(reader.next(), "v5 writer parses");
        for (const auto& f : fields)
            require(replay_same_bits(reader.number<double>(f.first), *f.second),
                    "steady double bit-identical: " + f.first);
        require(reader.number<bool>("replay_steady_has_key") == s.has_key &&
                    reader.number<bool>("replay_steady_has_offsets") == s.has_offsets &&
                    reader.number<bool>("replay_steady_has_held") == s.has_held &&
                    reader.number<bool>("replay_steady_front_seen") == s.front_seen,
                "steady flag round trip");
    }
    require(std::string(presenter_state_csv_filename) == "presenter_state_v5.csv" &&
                std::string(presenter_state_partial_filename) == "presenter_state_v5.csv.partial",
            "v5 file names");
}

} // namespace

int main() {
    try {
        steady_columns_round_trip_exactly();
        presenter_replay_values_round_trip_exactly();
        presenter_sidecar_tests();
        identity_round_trip();
        identity_containment();
        missing_and_non_private_configuration_are_disabled();
        queue_capacity_parsing_is_strict_and_clamped();
        id_lists_are_sorted_unique_and_bounded();
        queued_samples_use_fixed_bounded_storage();
        serialization_is_deterministic_locale_independent_and_escaped();
        source_frame_timestamps_record_regressions();
        writer_preserves_sample_order_and_counter_sequence();
        repeated_observer_lifecycles_release_writer_owned_sinks();
        contended_snapshot_sources_drop_whole_samples_without_waiting();
        callback_facing_snapshot_and_submission_do_not_allocate();
        source_and_queue_contention_drop_without_waiting();
        full_queue_drops_new_samples_without_waiting();
        data_write_failure_after_a_successful_batch_cannot_publish_canonical_output();
        finalization_failures_cannot_publish_an_acceptable_canonical_pair();
        throwing_writer_stages_are_contained_and_fail_closed();
        throwing_reporters_are_contained_without_double_counting();
        filesystem_startup_is_unique_and_open_failure_is_safe();
    } catch (const std::exception& error) {
        std::cerr << "runtime_observation_tests failed: " << error.what() << '\n';
        return 1;
    }
    std::cout << "runtime_observation_tests passed\n";
    return 0;
}
