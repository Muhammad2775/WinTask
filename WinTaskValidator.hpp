/*
 * WinTaskValidator.hpp
 * The WinTask proof-of-concept validation suite. It defines exactly forty
 * named test cases (TC-001 through TC-040), prints each result independently,
 * reports a useful explanation for failures/blocked prerequisites, and shows
 * aggregate PASS/FAIL/BLOCKED totals.
 *
 * The engine's ingestor and consumer threads are started and warmed with a
 * deterministic 36-request batch before any validator case uses them. The
 * benchmark's own timed batch uses the same warm-up contract. Standalone SPSC
 * stress cases use dedicated test threads and validate data integrity rather
 * than claiming target-machine performance.
 *
 * Target: Windows x64, C++26, Clang 23.1.5 + MSVC STL. On non-Windows hosts,
 * affinity-dependent test TC-033 is reported BLOCKED instead of being falsely
 * marked as passed.
 */

#pragma once

#include "WinTaskBenchmark.hpp"
#include "WinTaskEngine.hpp"
#include "WinTaskUtilities.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace wintask {

    enum class TestStatus : std::uint8_t { Pass, Fail, Blocked };

    struct TestCaseResult final {
        std::string id{};
        std::string name{};
        TestStatus status{TestStatus::Fail};
        std::string message{};
    };

    struct ValidationSummary final {
        std::size_t passed{0};
        std::size_t failed{0};
        std::size_t blocked{0};
        std::vector<TestCaseResult> results{};

        [[nodiscard]] bool AllPassed() const noexcept {
            return failed == 0U && blocked == 0U && passed == 40U;
        }
    };

    class WinTaskValidator final {
    public:
        [[nodiscard]] static ValidationSummary RunValidationSuite(std::ostream& output = std::cout) {
            ValidationSummary summary{};
            summary.results.reserve(40U);

            EngineOptions engine_options{};
    #if defined(_WIN32)
            engine_options.apply_affinity = true;
    #else
            engine_options.apply_affinity = false;
    #endif
            engine_options.request_avx2_transfer = true;
            WinTaskEngine engine(engine_options);

            std::string warmup_error;
            const bool warmed = engine.WarmUp(&warmup_error);
            if (warmed) {
                output << "[WARM-UP] PASS — ingestor and all three consumers processed 36 "
                        "untimed warm-up requests before validation runs.\n";
            } else {
                output << "[WARM-UP] FAIL — " << warmup_error << '\n';
            }

            const auto add = [&](const std::string_view id, const std::string_view name,
                                const TestStatus status, std::string message) {
                TestCaseResult result{std::string(id), std::string(name), status, std::move(message)};
                switch (status) {
                    case TestStatus::Pass: ++summary.passed; break;
                    case TestStatus::Fail: ++summary.failed; break;
                    case TestStatus::Blocked: ++summary.blocked; break;
                }
                output << '[' << StatusName(status) << "] " << result.id << " — "
                    << result.name << ": " << result.message << '\n';
                summary.results.push_back(std::move(result));
            };

            const auto run = [&](const std::string_view id, const std::string_view name, auto&& body) {
                try {
                    output.flush();
                    const TestCaseResult result = body();
                    add(id, name, result.status, result.message);
                } catch (const std::exception& exception) {
                    add(id, name, TestStatus::Fail, std::string("Unhandled test exception: ") + exception.what());
                } catch (...) {
                    add(id, name, TestStatus::Fail, "Unhandled non-standard exception.");
                }
            };

            // Group A — Structure and configuration.
            run("TC-001", "Request structure validation", [&] {
                const bool valid = sizeof(JobDescriptor) == 16U && sizeof(JobPayload) == 16U &&
                    sizeof(QueueSlot) == 32U && offsetof(JobDescriptor, job_id) == 4U &&
                    offsetof(JobDescriptor, ingress_qpc_ticks) == 8U &&
                    offsetof(QueueSlot, payload) == 16U && std::is_trivially_copyable_v<QueueSlot>;
                return MakeResult(valid, "16-byte descriptor + 16-byte payload = 32-byte trivially-copyable slot; offsets verified.",
                                "One or more required request sizes, offsets or type traits differ from the contract.");
            });

            run("TC-002", "Queue configuration and storage footprint", [&] {
                const bool valid = kQueueCapacity == 524'288U &&
                    kQueueBytesPerTier == 16U * 1024U * 1024U &&
                    kTotalQueueSlots == 1'572'864U && kTotalQueueBytes == 48U * 1024U * 1024U &&
                    std::has_single_bit(kQueueCapacity) && engine.QueueStorageBytes() == kTotalQueueBytes;
                return MakeResult(valid, "High=524,288, Medium=524,288, Low=524,288; 48 MiB reserved and partitioned upfront.",
                                "Queue capacity or the actual PMR arena allocation differs from the 48 MiB contract.");
            });

            run("TC-003", "Queue and cache-line alignment", [&] {
                alignas(kCacheLineBytes) std::array<QueueSlot, 8U> slots{};
                JobQueue queue(slots.data(), slots.size());
                const auto address = reinterpret_cast<std::uintptr_t>(slots.data());
                const bool valid = address % kCacheLineBytes == 0U && sizeof(QueueSlot) == 32U &&
                    alignof(JobQueue) >= kCacheLineBytes &&
                    (reinterpret_cast<std::uintptr_t>(std::addressof(queue)) % kCacheLineBytes) == 0U;
                return MakeResult(valid, "Queue backing storage and JobQueue object are 64-byte aligned; slot stride remains 32 bytes; head/tail use separate 64-byte control lines.",
                                "A queue allocation or control object is not aligned as required.");
            });

            run("TC-004", "Atomic and SIMD capability checks", [&] {
                std::atomic<std::uint64_t> probe{};
                const bool atomic_lock_free = probe.is_lock_free();
                const bool avx_compiled = IsAvx2Compiled();
                const bool avx_supported = IsAvx2Supported();
                const bool safe_avx_selection = !engine.Avx2TransferEnabled() || (avx_compiled && avx_supported);
                std::ostringstream message;
                message << "64-bit atomic runtime lock-free=" << (atomic_lock_free ? "yes" : "no")
                        << "; AVX2 compiled=" << (avx_compiled ? "yes" : "no")
                        << "; CPU supports AVX2=" << (avx_supported ? "yes" : "no")
                        << "; selected path=" << (engine.Avx2TransferEnabled() ? "AVX2" : "reference") << '.';
                return MakeResult(safe_avx_selection, message.str(),
                                "The AVX2 path was selected without both compile-time and runtime support.");
            });

            // Group B — Ingestion and data integrity.
            run("TC-005", "Severity routing validation", [&] {
                const bool valid = PriorityFromSeverity(1U) == PriorityClass::Low &&
                    PriorityFromSeverity(2U) == PriorityClass::Low &&
                    PriorityFromSeverity(3U) == PriorityClass::Medium &&
                    PriorityFromSeverity(4U) == PriorityClass::Medium &&
                    PriorityFromSeverity(5U) == PriorityClass::High;
                return MakeResult(valid, "Severity 1-2 => Low; 3-4 => Medium; 5 => High.",
                                "At least one severity value maps to the wrong queue.");
            });

            run("TC-006", "Invalid severity rejection", [&] {
                if (!warmed) { return Blocked("Engine warm-up failed: " + warmup_error); }
                std::array<RequestInput, 4U> invalid{
                    MakeValidRequest(1U, 0U, JobType::ValidateSession),
                    MakeValidRequest(2U, 6U, JobType::TelemetryLog),
                    MakeValidRequest(3U, 255U, JobType::ComputeSign),
                    MakeValidRequest(4U, 5U, static_cast<JobType>(99U))};
                const auto result = engine.RunBatch(invalid, false);
                const bool valid = result.complete && result.counters.requests_offered == 4U &&
                    result.counters.invalid_requests == 4U && result.counters.accepted == 0U;
                return MakeResult(valid, "All invalid severity/type values were rejected before publication and counted separately.",
                                "Invalid records entered a queue or invalid-request accounting did not match.");
            });

            run("TC-007", "Job-type classification and dispatch", [&] {
                if (!warmed) { return Blocked("Engine warm-up failed: " + warmup_error); }
                const std::array<RequestInput, 3U> requests{
                    MakeValidRequest(11U, 5U, JobType::ValidateSession),
                    MakeValidRequest(12U, 3U, JobType::TelemetryLog),
                    MakeValidRequest(13U, 1U, JobType::ComputeSign)};
                const auto result = engine.RunBatch(requests, true);
                const std::uint64_t records = result.records[0].size() + result.records[1].size() + result.records[2].size();
                const bool valid = result.complete && result.counters.completed == 3U && records == 3U;
                return MakeResult(valid, "All three declared job types were accepted and dispatched to a terminal handler result.",
                                "A job type was not dispatched or did not produce a terminal result.");
            });

            run("TC-008", "Request field preservation", [&] {
                alignas(kCacheLineBytes) std::array<QueueSlot, 8U> slots{};
                JobQueue queue(slots.data(), slots.size());
                QueueSlot input{};
                input.descriptor.type = static_cast<std::uint8_t>(JobType::TelemetryLog);
                input.descriptor.severity = 4U;
                input.descriptor.urgency = 217U;
                input.descriptor.job_id = 0xA1B2C3D4U;
                input.descriptor.ingress_qpc_ticks = 0x1020304050607080ULL;
                input.payload.user_id = 0x12345678U;
                input.payload.request_parameter = 0x90ABCDEFU;
                input.payload.session_signature = 0xFEDCBA0987654321ULL;
                const bool pushed = queue.TryPush(input);
                QueueSlot output{};
                const bool popped = queue.TryPop(output);
                const bool valid = pushed && popped &&
                    std::memcmp(&input, &output, sizeof(QueueSlot)) == 0;
                return MakeResult(valid, "All 32 bytes of descriptor and payload survived queue publication and consumption unchanged.",
                                "A field changed or the queue failed to preserve the full request slot.");
            });

            // Group C — SPSC queue correctness.
            run("TC-009", "Empty queue dequeue", [&] {
                alignas(kCacheLineBytes) std::array<QueueSlot, 8U> slots{};
                JobQueue queue(slots.data(), slots.size());
                QueueSlot output{};
                const bool valid = queue.Empty() && !queue.TryPop(output) && queue.Occupancy() == 0U;
                return MakeResult(valid, "An empty queue reports no item and does not change occupancy.",
                                "Empty dequeue returned an item or changed queue state.");
            });

            run("TC-010", "FIFO ordering", [&] {
                alignas(kCacheLineBytes) std::array<QueueSlot, 8U> slots{};
                JobQueue queue(slots.data(), slots.size());
                bool valid = true;
                for (std::uint32_t id = 1U; id <= 8U; ++id) {
                    QueueSlot slot{};
                    slot.descriptor.job_id = id;
                    valid = valid && queue.TryPush(slot);
                }
                for (std::uint32_t expected = 1U; expected <= 8U; ++expected) {
                    QueueSlot slot{};
                    valid = valid && queue.TryPop(slot) && slot.descriptor.job_id == expected;
                }
                valid = valid && queue.Empty();
                return MakeResult(valid, "Eight requests were consumed in their original insertion order.",
                                "The queue reordered, lost or duplicated one or more requests.");
            });

            run("TC-011", "Full queue rejection", [&] {
                alignas(kCacheLineBytes) std::array<QueueSlot, 8U> slots{};
                JobQueue queue(slots.data(), slots.size());
                bool valid = true;
                for (std::uint32_t id = 1U; id <= 8U; ++id) {
                    QueueSlot slot{};
                    slot.descriptor.job_id = id;
                    valid = valid && queue.TryPush(slot);
                }
                QueueSlot overflow{};
                overflow.descriptor.job_id = 99U;
                const bool accepted_overflow = queue.TryPush(overflow);
                valid = valid && !accepted_overflow && queue.Occupancy() == queue.Capacity();
                for (std::uint32_t expected = 1U; expected <= 8U; ++expected) {
                    QueueSlot slot{};
                    valid = valid && queue.TryPop(slot) && slot.descriptor.job_id == expected;
                }
                return MakeResult(valid, "The ninth item was rejected and none of the eight occupied slots was overwritten.",
                                "A full queue accepted an overflow item or corrupted existing entries.");
            });

            run("TC-012", "Ring wraparound and slot reuse", [&] {
                alignas(kCacheLineBytes) std::array<QueueSlot, 8U> slots{};
                JobQueue queue(slots.data(), slots.size());
                bool valid = true;
                for (std::uint32_t id = 0U; id < 40U; ++id) {
                    QueueSlot input{};
                    input.descriptor.job_id = id;
                    while (!queue.TryPush(input)) { CpuPause(); }
                    QueueSlot output{};
                    while (!queue.TryPop(output)) { CpuPause(); }
                    valid = valid && output.descriptor.job_id == id;
                }
                return MakeResult(valid && queue.Empty(), "Five complete physical-ring wraparounds reused slots without loss or reordering.",
                                "Masked indexing or slot reuse failed during wraparound.");
            });

            run("TC-013", "Occupancy and counter invariants", [&] {
                alignas(kCacheLineBytes) std::array<QueueSlot, 16U> slots{};
                JobQueue queue(slots.data(), slots.size());
                bool valid = queue.Occupancy() == 0U;
                for (std::uint32_t id = 0U; id < 16U; ++id) {
                    QueueSlot input{}; input.descriptor.job_id = id;
                    valid = valid && queue.TryPush(input) && queue.Occupancy() <= queue.Capacity();
                }
                valid = valid && queue.Occupancy() == 16U && queue.PeakOccupancy() == 16U;
                for (std::uint32_t id = 0U; id < 16U; ++id) {
                    QueueSlot output{};
                    valid = valid && queue.TryPop(output) && queue.Occupancy() <= queue.Capacity();
                }
                valid = valid && queue.Empty();

                // Start the second ring near UINT64_MAX and cross the wrap point
                // while it is full. This validates modular occupancy arithmetic,
                // not merely masked physical-slot wraparound.
                constexpr std::uint64_t initial_counter =
                    std::numeric_limits<std::uint64_t>::max() - 7U;
                JobQueue rollover_queue(slots.data(), slots.size(), false, initial_counter);
                for (std::uint32_t id = 0U; id < 16U; ++id) {
                    QueueSlot input{}; input.descriptor.job_id = id;
                    valid = valid && rollover_queue.TryPush(input);
                }
                valid = valid && rollover_queue.Occupancy() == rollover_queue.Capacity();
                QueueSlot overflow{};
                valid = valid && !rollover_queue.TryPush(overflow);
                for (std::uint32_t id = 0U; id < 16U; ++id) {
                    QueueSlot output{};
                    valid = valid && rollover_queue.TryPop(output) &&
                        output.descriptor.job_id == id;
                }
                valid = valid && rollover_queue.Empty() && rollover_queue.Occupancy() == 0U;
                return MakeResult(valid, "Empty/partial/full transitions and uint64_t counter rollover maintain occupancy within [0, capacity].",
                                "Observed occupancy, modular counter arithmetic or slot ordering failed across uint64_t rollover.");
            });

            run("TC-014", "Producer publication visibility", [&] {
                constexpr std::uint32_t warmup_count = 2'048U;
                constexpr std::uint32_t count = 100'000U;
                alignas(kCacheLineBytes) std::array<QueueSlot, 1024U> slots{};
                JobQueue queue(slots.data(), slots.size());
                std::atomic<bool> valid{true};
                std::atomic<std::uint32_t> warmed_threads{0U};
                std::atomic<bool> start_validation{false};
                const auto make_input = [](const std::uint32_t id) {
                    QueueSlot input{};
                    input.descriptor.job_id = id;
                    input.descriptor.severity = static_cast<std::uint8_t>((id % 5U) + 1U);
                    input.payload.user_id = id * 3U + 1U;
                    input.payload.request_parameter = id ^ 0x55AA55AAU;
                    input.payload.session_signature =
                        (static_cast<std::uint64_t>(input.payload.user_id) << 32U) |
                        input.payload.request_parameter;
                    return input;
                };
                const auto validate_item = [&](const std::uint32_t expected) {
                    QueueSlot* item = nullptr;
                    while (!queue.TryPeek(item)) { CpuPause(); }
                    if (item->descriptor.job_id != expected ||
                        item->payload.user_id != expected * 3U + 1U ||
                        item->payload.request_parameter != (expected ^ 0x55AA55AAU) ||
                        item->payload.session_signature !=
                            ((static_cast<std::uint64_t>(item->payload.user_id) << 32U) |
                            item->payload.request_parameter)) {
                        valid.store(false, std::memory_order_relaxed);
                    }
                    queue.Release();
                };
                std::thread producer([&] {
                    for (std::uint32_t id = 0U; id < warmup_count; ++id) {
                        const QueueSlot input = make_input(id);
                        while (!queue.TryPush(input)) { CpuPause(); }
                    }
                    WaitForTwoThreadWarmupBarrier(warmed_threads, start_validation);
                    for (std::uint32_t id = warmup_count; id < warmup_count + count; ++id) {
                        const QueueSlot input = make_input(id);
                        while (!queue.TryPush(input)) { CpuPause(); }
                    }
                });
                std::thread consumer([&] {
                    for (std::uint32_t expected = 0U; expected < warmup_count; ++expected) {
                        validate_item(expected);
                    }
                    WaitForTwoThreadWarmupBarrier(warmed_threads, start_validation);
                    for (std::uint32_t expected = warmup_count;
                        expected < warmup_count + count; ++expected) {
                        validate_item(expected);
                    }
                });
                producer.join();
                consumer.join();
                return MakeResult(valid.load(std::memory_order_relaxed) && queue.Empty(),
                                "Producer/consumer threads processed 2,048 untimed warm-up records, then 100,000 correlated records without partial or mixed publication.",
                                "Thread warm-up or publication integrity failed; the consumer observed inconsistent descriptor/payload data.");
            });

            run("TC-015", "Consumer reclamation safety", [&] {
                alignas(kCacheLineBytes) std::array<QueueSlot, 2U> slots{};
                JobQueue queue(slots.data(), slots.size());
                QueueSlot first{}; first.descriptor.job_id = 1U;
                QueueSlot second{}; second.descriptor.job_id = 2U;
                QueueSlot third{}; third.descriptor.job_id = 3U;
                bool valid = queue.TryPush(first) && queue.TryPush(second);
                QueueSlot* held = nullptr;
                valid = valid && queue.TryPeek(held) && held != nullptr && held->descriptor.job_id == 1U;
                valid = valid && !queue.TryPush(third);
                valid = valid && held->descriptor.job_id == 1U;
                queue.Release();
                valid = valid && queue.TryPush(third);
                QueueSlot output{};
                valid = valid && queue.TryPop(output) && output.descriptor.job_id == 2U;
                valid = valid && queue.TryPop(output) && output.descriptor.job_id == 3U;
                return MakeResult(valid && queue.Empty(), "A slot held by the consumer was not reusable until Release published reclamation.",
                                "The producer overwrote a slot before consumer reclamation.");
            });

            run("TC-016", "Sustained SPSC sequence-integrity stress", [&] {
                constexpr std::uint32_t warmup_count = 4'096U;
                constexpr std::uint32_t count = 500'000U;
                alignas(kCacheLineBytes) std::array<QueueSlot, 4096U> slots{};
                JobQueue queue(slots.data(), slots.size());
                std::atomic<bool> valid{true};
                std::atomic<std::uint32_t> warmed_threads{0U};
                std::atomic<bool> start_stress{false};
                const auto make_input = [](const std::uint32_t id) {
                    QueueSlot input{};
                    input.descriptor.job_id = id;
                    input.payload.session_signature = 0xD6E8FEB86659FD93ULL ^ id;
                    return input;
                };
                const auto validate_item = [&](const std::uint32_t expected) {
                    QueueSlot* item = nullptr;
                    while (!queue.TryPeek(item)) { CpuPause(); }
                    if (item->descriptor.job_id != expected ||
                        item->payload.session_signature != (0xD6E8FEB86659FD93ULL ^ expected)) {
                        valid.store(false, std::memory_order_relaxed);
                    }
                    queue.Release();
                };
                std::thread producer([&] {
                    for (std::uint32_t id = 1U; id <= warmup_count; ++id) {
                        const QueueSlot input = make_input(id);
                        while (!queue.TryPush(input)) { CpuPause(); }
                    }
                    WaitForTwoThreadWarmupBarrier(warmed_threads, start_stress);
                    for (std::uint32_t id = warmup_count + 1U;
                        id <= warmup_count + count; ++id) {
                        const QueueSlot input = make_input(id);
                        while (!queue.TryPush(input)) { CpuPause(); }
                    }
                });
                std::thread consumer([&] {
                    for (std::uint32_t expected = 1U; expected <= warmup_count; ++expected) {
                        validate_item(expected);
                    }
                    WaitForTwoThreadWarmupBarrier(warmed_threads, start_stress);
                    for (std::uint32_t expected = warmup_count + 1U;
                        expected <= warmup_count + count; ++expected) {
                        validate_item(expected);
                    }
                });
                producer.join();
                consumer.join();
                return MakeResult(valid.load(std::memory_order_relaxed) && queue.Empty(),
                                "Producer/consumer threads processed 4,096 untimed warm-up jobs, then 500,000 uniquely identified jobs without loss, duplication, reordering or corruption.",
                                "SPSC thread warm-up or sustained sequence-integrity stress failed.");
            });

            // Group D — Concurrency and lifecycle.
            run("TC-017", "Three-queue simultaneous execution", [&] {
                if (!warmed) { return Blocked("Engine warm-up failed: " + warmup_error); }
                WorkloadGenerator generator(0x123456789ABCDEF0ULL);
                const auto requests = generator.Generate(30'000U);
                const auto result = engine.RunBatch(requests, true);
                const bool valid = result.complete && result.counters.completed > 0U &&
                    result.counters.queues[0].completed > 0U &&
                    result.counters.queues[1].completed > 0U &&
                    result.counters.queues[2].completed > 0U;
                return MakeResult(valid, "All three warmed consumers processed their own queues concurrently with reconciled counts.",
                                "One or more priority consumers failed to make progress or accounting did not reconcile.");
            });

            run("TC-018", "Priority-tier isolation and independent progress", [&] {
                if (!warmed) { return Blocked("Engine warm-up failed: " + warmup_error); }
                std::vector<RequestInput> requests;
                requests.reserve(12'000U);
                for (std::uint32_t id = 1U; id <= 12'000U; ++id) {
                    requests.push_back(MakeValidRequest(id, 5U, JobType::TelemetryLog));
                }
                const auto result = engine.RunBatch(requests, false);
                const bool valid = result.complete && result.counters.queues[0].completed == 12'000U &&
                    result.counters.queues[1].accepted == 0U && result.counters.queues[2].accepted == 0U;
                return MakeResult(valid, "High-only traffic completed entirely in High; Medium/Low queues received no borrowed work.",
                                "Work crossed priority tiers or the selected tier failed to process its own workload.");
            });

            run("TC-019", "Job-state transition validation", [&] {
                if (!warmed) { return Blocked("Engine warm-up failed: " + warmup_error); }
                const std::array<RequestInput, 2U> requests{
                    MakeValidRequest(201U, 5U, JobType::ComputeSign),
                    [] { auto request = MakeValidRequest(202U, 5U, JobType::ComputeSign);
                        request.flags = kFlagForceSyntheticFailure; return request; }()};
                const auto result = engine.RunBatch(requests, true);
                bool valid = result.complete && result.counters.completed == 1U && result.counters.failed == 1U;
                for (const auto& record : result.records[0]) {
                    valid = valid && (record.status == JobState::Completed || record.status == JobState::Failed);
                }
                return MakeResult(valid, "Requests reached Completed or Failed; reserved Yielded/Cancelled states were not used.",
                                "Terminal state/status values were inconsistent or a reserved state was used.");
            });

            run("TC-020", "Graceful shutdown and drain", [&] {
                EngineOptions shutdown_options{};
    #if defined(_WIN32)
                shutdown_options.apply_affinity = true;
    #else
                shutdown_options.apply_affinity = false;
    #endif
                WinTaskEngine shutdown_engine(shutdown_options);
                std::string local_warmup_error;
                if (!shutdown_engine.WarmUp(&local_warmup_error)) {
                    return Blocked("Lifecycle test engine could not warm its workers: " + local_warmup_error);
                }
                WorkloadGenerator generator(0xC001D00DULL);
                const auto requests = generator.Generate(20'000U);
                const auto result = shutdown_engine.RunBatch(requests, false);
                const bool drained = result.complete && result.counters.accepted ==
                    result.counters.completed + result.counters.failed;
                shutdown_engine.Shutdown();
                const bool stopped = !shutdown_engine.IsStarted();
                return MakeResult(drained && stopped,
                                "20,000 requests drained; explicit shutdown returned with all four worker threads joined.",
                                "Accepted work remained pending or worker shutdown did not complete.");
            });

            // Group E — Load shedding and accounting.
            run("TC-021", "Per-tier saturation and isolation", [&] {
                alignas(kCacheLineBytes) std::array<QueueSlot, 8U> high_slots{};
                alignas(kCacheLineBytes) std::array<QueueSlot, 8U> medium_slots{};
                alignas(kCacheLineBytes) std::array<QueueSlot, 8U> low_slots{};
                JobQueue high(high_slots.data(), high_slots.size());
                JobQueue medium(medium_slots.data(), medium_slots.size());
                JobQueue low(low_slots.data(), low_slots.size());
                bool valid = true;
                for (std::uint32_t id = 0U; id < 8U; ++id) {
                    QueueSlot slot{}; slot.descriptor.job_id = id;
                    valid = valid && high.TryPush(slot) && medium.TryPush(slot) && low.TryPush(slot);
                }
                QueueSlot overflow{};
                valid = valid && !high.TryPush(overflow) && !medium.TryPush(overflow) && !low.TryPush(overflow);
                valid = valid && high.Occupancy() == 8U && medium.Occupancy() == 8U && low.Occupancy() == 8U;
                return MakeResult(valid, "Each simulated tier filled to its own capacity and rejected the next item independently.",
                                "A tier accepted beyond capacity or depended on another tier's free slots.");
            });

            run("TC-022", "Load-shedding classification", [&] {
                alignas(kCacheLineBytes) std::array<QueueSlot, 4U> slots{};
                JobQueue queue(slots.data(), slots.size());
                for (std::uint32_t id = 0U; id < 4U; ++id) {
                    QueueSlot slot{}; slot.descriptor.job_id = id;
                    if (!queue.TryPush(slot)) { return Fail("Queue rejected before reaching its configured capacity."); }
                }
                QueueSlot rejected{}; rejected.descriptor.job_id = 99U;
                const bool full_rejection = !queue.TryPush(rejected);
                const std::string classification = full_rejection ? "simulated capacity rejection (HTTP 429 label only)" : "incorrectly admitted";
                return MakeResult(full_rejection, classification + "; no actual HTTP response or network listener is implemented.",
                                "The full destination queue did not reject the offered item.");
            });

            run("TC-023", "Request-accounting reconciliation", [&] {
                if (!warmed) { return Blocked("Engine warm-up failed: " + warmup_error); }
                std::vector<RequestInput> requests;
                requests.reserve(30U);
                for (std::uint32_t id = 1U; id <= 20U; ++id) {
                    auto request = MakeValidRequest(id, static_cast<std::uint8_t>((id % 5U) + 1U),
                                                    JobType::ComputeSign);
                    if (id <= 15U) { request.flags = kFlagForceSyntheticFailure; }
                    requests.push_back(request);
                }
                for (std::uint32_t id = 21U; id <= 30U; ++id) {
                    requests.push_back(MakeValidRequest(id, 9U, JobType::TelemetryLog));
                }
                const auto result = engine.RunBatch(requests, false);
                const bool valid = result.complete && result.counters.requests_offered == 30U &&
                    result.counters.valid_requests_offered == 20U && result.counters.invalid_requests == 10U &&
                    result.counters.accepted == 20U && result.counters.completed == 5U &&
                    result.counters.failed == 15U && result.counters.capacity_rejected == 0U;
                return MakeResult(valid, "Offered=30, valid=20, invalid=10, accepted=20, completed=5, failed=15, rejected=0; all identities reconcile.",
                                "Overall or per-queue offered/accepted/completed/failed/rejected identities did not reconcile.");
            });

            run("TC-024", "Queue recovery after saturation", [&] {
                alignas(kCacheLineBytes) std::array<QueueSlot, 4U> slots{};
                JobQueue queue(slots.data(), slots.size());
                for (std::uint32_t id = 0U; id < 4U; ++id) {
                    QueueSlot slot{}; slot.descriptor.job_id = id;
                    if (!queue.TryPush(slot)) { return Fail("Initial fill failed unexpectedly."); }
                }
                QueueSlot overflow{};
                if (queue.TryPush(overflow)) { return Fail("Saturated queue accepted overflow."); }
                QueueSlot consumed{};
                const bool drained = queue.TryPop(consumed) && queue.TryPop(consumed);
                QueueSlot fresh{}; fresh.descriptor.job_id = 42U;
                const bool recovered = queue.TryPush(fresh) && queue.Occupancy() == 3U;
                return MakeResult(drained && recovered, "Two released slots became reusable without reinitializing the queue.",
                                "Queue occupancy failed to recover after consumer reclamation.");
            });

            // Group F — Job handlers and request semantics.
            run("TC-025", "Synthetic session-validation handler", [&] {
                QueueSlot valid{};
                auto input = MakeValidRequest(1U, 5U, JobType::ValidateSession);
                valid.descriptor.type = static_cast<std::uint8_t>(input.type);
                valid.payload.user_id = input.user_id;
                valid.payload.request_parameter = input.request_parameter;
                valid.payload.session_signature = input.session_signature;
                const auto good = ExecuteSyntheticJob(valid);
                valid.payload.session_signature ^= 1U;
                const auto bad = ExecuteSyntheticJob(valid);
                return MakeResult(good.succeeded && !bad.succeeded,
                                "Known synthetic session token is accepted and a one-bit-corrupted token is rejected; this is not cryptographic authentication.",
                                "Deterministic session validation did not distinguish the known valid/invalid fixture.");
            });

            run("TC-026", "Synthetic telemetry-processing handler", [&] {
                QueueSlot slot{};
                slot.descriptor.type = static_cast<std::uint8_t>(JobType::TelemetryLog);
                slot.payload.user_id = 17U;
                slot.payload.request_parameter = 0x12345678U;
                slot.payload.session_signature = 0xABCDEF0123456789ULL;
                const auto first = ExecuteSyntheticJob(slot);
                const auto second = ExecuteSyntheticJob(slot);
                return MakeResult(first.succeeded && second.succeeded && first.value == second.value,
                                "Bounded in-memory telemetry transformation is deterministic and performs no synchronous file I/O.",
                                "Telemetry handler failed or produced inconsistent output for identical input.");
            });

            run("TC-027", "Synthetic compute/sign transformation", [&] {
                QueueSlot slot{};
                slot.descriptor.type = static_cast<std::uint8_t>(JobType::ComputeSign);
                slot.payload.session_signature = 0x0123456789ABCDEFULL;
                const auto first = ExecuteSyntheticJob(slot);
                const auto second = ExecuteSyntheticJob(slot);
                return MakeResult(first.succeeded && second.succeeded && first.value == second.value,
                                "Bit-mixing/rotation transformation is deterministic for identical input; it is not a signature algorithm.",
                                "The synthetic transformation failed or was not deterministic.");
            });

            run("TC-028", "Urgency-field preservation", [&] {
                if (!warmed) { return Blocked("Engine warm-up failed: " + warmup_error); }
                std::array<RequestInput, 3U> requests{
                    MakeValidRequest(301U, 5U, JobType::TelemetryLog, 0U),
                    MakeValidRequest(302U, 5U, JobType::TelemetryLog, 128U),
                    MakeValidRequest(303U, 5U, JobType::TelemetryLog, 255U)};
                const auto result = engine.RunBatch(requests, true);
                std::array<bool, 256U> urgency_seen{};
                for (const auto& record : result.records[0]) { urgency_seen[record.urgency] = true; }
                const bool valid = result.complete && urgency_seen[0U] && urgency_seen[128U] && urgency_seen[255U];
                return MakeResult(valid, "Urgency values 0/128/255 survived processing and were reported without changing FIFO semantics.",
                                "Urgency metadata changed or a request was reordered/dropped.");
            });

            run("TC-029", "Terminal state and status consistency", [&] {
                if (!warmed) { return Blocked("Engine warm-up failed: " + warmup_error); }
                auto failed_request = MakeValidRequest(401U, 5U, JobType::TelemetryLog);
                failed_request.flags = kFlagForceSyntheticFailure;
                const std::array<RequestInput, 2U> requests{
                    MakeValidRequest(400U, 5U, JobType::TelemetryLog), failed_request};
                const auto result = engine.RunBatch(requests, true);
                bool saw_completed = false;
                bool saw_failed = false;
                for (const auto& record : result.records[0]) {
                    saw_completed = saw_completed || record.status == JobState::Completed;
                    saw_failed = saw_failed || record.status == JobState::Failed;
                }
                return MakeResult(result.complete && saw_completed && saw_failed,
                                "Terminal diagnostic status matches the successful and failed handler outcomes.",
                                "A terminal request status did not match its handler outcome.");
            });

            run("TC-030", "Unsupported job-type handling", [&] {
                if (!warmed) { return Blocked("Engine warm-up failed: " + warmup_error); }
                RequestInput unsupported = MakeValidRequest(500U, 3U, JobType::TelemetryLog);
                unsupported.type = static_cast<JobType>(0xFEU);
                const auto result = engine.RunBatch(std::span<const RequestInput>(&unsupported, 1U), false);
                return MakeResult(result.complete && result.counters.invalid_requests == 1U &&
                                result.counters.accepted == 0U,
                                "Unsupported job type was counted as invalid before queue publication/handler dispatch.",
                                "Unsupported job type reached an undefined handler or was not counted invalid.");
            });

            run("TC-031", "Handler-failure containment", [&] {
                if (!warmed) { return Blocked("Engine warm-up failed: " + warmup_error); }
                std::array<RequestInput, 3U> requests{
                    MakeValidRequest(601U, 5U, JobType::ComputeSign),
                    [] { auto r = MakeValidRequest(602U, 5U, JobType::ComputeSign);
                        r.flags = kFlagForceSyntheticFailure; return r; }(),
                    MakeValidRequest(603U, 5U, JobType::ComputeSign)};
                const auto result = engine.RunBatch(requests, true);
                return MakeResult(result.complete && result.counters.completed == 2U &&
                                result.counters.failed == 1U && result.counters.accepted == 3U,
                                "A controlled failure was recorded once; the same consumer completed subsequent jobs.",
                                "Handler failure terminated the consumer or corrupted subsequent processing.");
            });

            run("TC-032", "Mixed job types across all priorities", [&] {
                if (!warmed) { return Blocked("Engine warm-up failed: " + warmup_error); }
                std::vector<RequestInput> requests;
                requests.reserve(900U);
                for (std::uint32_t id = 0U; id < 900U; ++id) {
                    constexpr std::array<std::uint8_t, 3U> severity{5U, 3U, 1U};
                    constexpr std::array<JobType, 3U> types{
                        JobType::ValidateSession, JobType::TelemetryLog, JobType::ComputeSign};
                    requests.push_back(MakeValidRequest(id + 1U, severity[id % 3U], types[id % 3U]));
                }
                const auto result = engine.RunBatch(requests, true);
                const std::uint64_t row_count = result.records[0].size() +
                    result.records[1].size() + result.records[2].size();
                return MakeResult(result.complete && result.counters.completed == requests.size() &&
                                row_count == requests.size() &&
                                result.counters.queues[0].completed > 0U &&
                                result.counters.queues[1].completed > 0U &&
                                result.counters.queues[2].completed > 0U,
                                "All three job types reached their assigned handler across High/Medium/Low with one terminal record per request.",
                                "Mixed dispatch lost request/type/priority associations or failed accounting.");
            });

            // Group G — Windows platform, diagnostics and visualization.
            run("TC-033", "Thread-affinity validation", [&] {
    #if defined(_WIN32)
                if (!warmed) { return Blocked("Engine warm-up failed: " + warmup_error); }
                const auto affinity = engine.AffinityResults();
                const bool valid = std::all_of(affinity.begin(), affinity.end(),
                                            [](const AffinityResult& result) { return result.applied; });
                std::ostringstream message;
                message << "Ingestor=0, High=2, Medium=4, Low=6; ";
                for (const auto& item : affinity) { message << item.detail << "; "; }
                return MakeResult(valid, message.str(), "At least one worker affinity assignment failed; inspect Win32 error and processor topology.");
    #else
                return Blocked("This host is Linux; the required Windows processor-affinity mapping must be verified on the target Windows machine.");
    #endif
            });

            run("TC-034", "QPC timing and fractional microsecond conversion", [&] {
                QpcClock clock;
                const std::int64_t frequency = clock.Frequency();
                const std::int64_t test_ticks = frequency > 0 ? frequency / 7 : 0;
                const double expected_microseconds = frequency > 0
                    ? (static_cast<double>(test_ticks) * 1'000'000.0) / static_cast<double>(frequency)
                    : 0.0;
                const double converted = clock.TicksToMicroseconds(test_ticks);
                const auto sample = MakeValidRequest(701U, 5U, JobType::ComputeSign);
                const auto result = warmed
                    ? engine.RunBatch(std::span<const RequestInput>(&sample, 1U), true)
                    : EngineRunResult{};
                const bool has_terminal_record = result.records[0].size() == 1U;
                double measured_request_latency = 0.0;
                if (has_terminal_record) {
                    measured_request_latency = clock.TicksToMicroseconds(
                        result.records[0][0].completion_qpc - result.records[0][0].ingress_qpc);
                }
                const bool valid = clock.IsInitialized() && frequency > 0 && test_ticks > 0 &&
                    std::abs(converted - expected_microseconds) < 1e-9 &&
                    std::isfinite(converted) && result.complete &&
                    result.counters.completed == 1U && has_terminal_record &&
                    measured_request_latency >= 0.0 &&
                    result.timing.measurement_duration_microseconds + 0.01 >= measured_request_latency;
                return MakeResult(valid, "Cached QPC frequency converts a fractional tick interval correctly; the terminal record and run boundary include ingress-to-terminal latency.",
                                "QPC initialization, fractional conversion, terminal record or run-duration boundary failed.");
            });

            run("TC-035", "Dual-CSV and offline visualization validation", [&] {
                const VisualizerFixtureResult fixture =
                    WinTaskBenchmark::RunVisualizerFixtureValidation();
                if (!fixture.available) { return Blocked(fixture.message); }
                return MakeResult(fixture.passed, fixture.message,
                                fixture.message.empty() ? "Visualizer fixture validation failed." : fixture.message);
            });

            // Group H — Performance and scalability. Worker threads were warmed
            // above and remain alive throughout these batches.
            run("TC-036", "Baseline mixed-traffic benchmark", [&] {
                if (!warmed) { return Blocked("Engine warm-up failed: " + warmup_error); }
                WorkloadGenerator generator(0xA5A5A5A55A5A5A5AULL);
                const auto requests = generator.Generate(50'000U);
                const auto result = engine.RunBatch(requests, false);
                const double throughput = result.timing.measurement_duration_microseconds > 0.0
                    ? static_cast<double>(result.counters.completed) /
                        (result.timing.measurement_duration_microseconds / 1'000'000.0) : 0.0;
                std::ostringstream message;
                message << "offered=" << result.counters.requests_offered
                        << ", accepted=" << result.counters.accepted
                        << ", completed=" << result.counters.completed
                        << ", completed throughput=" << std::fixed << std::setprecision(2)
                        << throughput << " requests/s";
                const bool valid = result.complete && result.counters.requests_offered == requests.size() &&
                    result.timing.measurement_duration_microseconds > 0.0;
                return MakeResult(valid, message.str(), "Baseline run did not complete or produced an invalid/zero measurement interval.");
            });

            run("TC-037", "One-million-request workload volume", [&] {
                if (!warmed) { return Blocked("Engine warm-up failed: " + warmup_error); }
                WorkloadGenerator generator(0xBADC0FFEE0DDF00DULL);
                const auto requests = generator.Generate(1'000'000U);
                const auto result = engine.RunBatch(requests, false);
                const bool valid = result.complete && result.counters.requests_offered == 1'000'000U &&
                    result.counters.accepted == result.counters.completed + result.counters.failed;
                std::ostringstream message;
                message << "1,000,000 attempts processed; complete=" << result.complete
                        << ", offered=" << result.counters.requests_offered
                        << ", valid=" << result.counters.valid_requests_offered
                        << ", invalid=" << result.counters.invalid_requests
                        << ", accepted=" << result.counters.accepted
                        << ", completed=" << result.counters.completed
                        << ", failed=" << result.counters.failed
                        << ", capacity rejected=" << result.counters.capacity_rejected
                        << ". This is request volume, not a per-second claim.";
                if (!result.diagnostic.empty()) { message << " diagnostic=" << result.diagnostic; }
                return MakeResult(valid, message.str(), message.str());
            });

            run("TC-038", "One-million-requests-per-second target measurement", [&] {
                if (!warmed) { return Blocked("Engine warm-up failed: " + warmup_error); }
                WorkloadGenerator generator(0x13579BDF2468ACE0ULL);
                const auto requests = generator.Generate(250'000U);
                const auto result = engine.RunBatch(requests, false);
                if (!result.complete || result.timing.measurement_duration_microseconds <= 0.0) {
                    std::ostringstream diagnostic;
                    diagnostic << "The target measurement produced an incomplete run or zero duration; offered="
                            << result.counters.requests_offered << ", accepted=" << result.counters.accepted
                            << ", completed=" << result.counters.completed << ", failed=" << result.counters.failed
                            << ", rejected=" << result.counters.capacity_rejected
                            << ", duration_us=" << result.timing.measurement_duration_microseconds
                            << ", reason=" << result.diagnostic;
                    return Fail(diagnostic.str());
                }
                const double throughput = static_cast<double>(result.counters.completed) /
                    (result.timing.measurement_duration_microseconds / 1'000'000.0);
                std::ostringstream message;
                message << "measured completed throughput=" << std::fixed << std::setprecision(2)
                        << throughput << " requests/s; stretch target="
                        << (throughput >= 1'000'000.0 ? "reached" : "not reached")
                        << ". Not reaching the stretch target is informational, not a correctness failure.";
                return Pass(message.str());
            });

            run("TC-039", "Priority-distribution sensitivity", [&] {
                if (!warmed) { return Blocked("Engine warm-up failed: " + warmup_error); }
                WorkloadGenerator generator(0xCAFEBABE12345678ULL);
                auto balanced = generator.Generate(60'000U);
                const auto balanced_result = engine.RunBatch(balanced, false);
                std::vector<RequestInput> skewed;
                skewed.reserve(60'000U);
                for (std::uint32_t id = 1U; id <= 60'000U; ++id) {
                    const std::uint8_t severity = id <= 48'000U ? 5U : id <= 54'000U ? 3U : 1U;
                    skewed.push_back(MakeValidRequest(id, severity,
                        static_cast<JobType>((id % 3U) + 1U)));
                }
                const auto skewed_result = engine.RunBatch(skewed, false);
                const bool valid = balanced_result.complete && skewed_result.complete &&
                    balanced_result.counters.completed > 0U && skewed_result.counters.completed > 0U &&
                    skewed_result.counters.queues[0].valid_requests_offered == 48'000U &&
                    skewed_result.counters.queues[1].valid_requests_offered == 6'000U &&
                    skewed_result.counters.queues[2].valid_requests_offered == 6'000U;
                return MakeResult(valid, "Balanced and 80/10/10 High/Medium/Low profiles both reconciled; skewed routed counts were 48,000/6,000/6,000.",
                                "Priority distribution was not preserved or either comparative run failed accounting.");
            });

            run("TC-040", "AVX2 versus reference slot transfer", [&] {
                if (!IsAvx2Compiled() || !IsAvx2Supported()) {
                    return Blocked("AVX2 transfer comparison requires both AVX2 compilation and runtime CPU support; the reference path remains available.");
                }
                constexpr std::size_t count = 4096U;
                std::vector<QueueSlot> source(count);
                std::vector<QueueSlot> reference(count);
                std::vector<QueueSlot> avx2(count);
                for (std::size_t index = 0; index < count; ++index) {
                    source[index].descriptor.job_id = static_cast<std::uint32_t>(index);
                    source[index].payload.session_signature = 0x9E3779B97F4A7C15ULL ^ index;
                }
                QpcClock clock;
                constexpr std::size_t repetitions = 100U;
                const std::int64_t reference_start = clock.Now();
                for (std::size_t repeat = 0; repeat < repetitions; ++repeat) {
                    for (std::size_t index = 0; index < count; ++index) {
                        CopyQueueSlotReference(source[index], reference[index]);
                    }
                }
                const std::int64_t reference_end = clock.Now();
                const std::int64_t avx_start = clock.Now();
                for (std::size_t repeat = 0; repeat < repetitions; ++repeat) {
                    for (std::size_t index = 0; index < count; ++index) {
                        (void)CopyQueueSlotAvx2(source[index], avx2[index]);
                    }
                }
                const std::int64_t avx_end = clock.Now();
                const bool identical = std::memcmp(reference.data(), avx2.data(), count * sizeof(QueueSlot)) == 0 &&
                    std::memcmp(source.data(), avx2.data(), count * sizeof(QueueSlot)) == 0;
                const double reference_us = clock.TicksToMicroseconds(reference_end - reference_start);
                const double avx_us = clock.TicksToMicroseconds(avx_end - avx_start);
                std::ostringstream message;
                message << "4096-slot x 100 copy fixture: reference=" << reference_us
                        << " µs, AVX2=" << avx_us << " µs; identical records="
                        << (identical ? "yes" : "no") << ". Copy microbenchmark is diagnostic, not a guaranteed cycle count.";
                return MakeResult(identical, message.str(), "AVX2/reference outputs differed or the copy comparison failed.");
            });

            if (summary.results.size() != 40U) {
                output << "INTERNAL ERROR: expected exactly 40 test cases, executed "
                    << summary.results.size() << ".\n";
                ++summary.failed;
            }

            output << "\n================ WinTask Validation Summary ================\n"
                << "Passed : " << summary.passed << '\n'
                << "Failed : " << summary.failed << '\n'
                << "Blocked: " << summary.blocked << '\n'
                << "Total  : " << summary.results.size() << " / 40\n"
                << "Result : " << (summary.AllPassed() ? "ALL PASSED" : "NOT READY FOR BENCHMARK SIGN-OFF")
                << '\n';
            return summary;
        }

    private:
        static void WaitForTwoThreadWarmupBarrier(std::atomic<std::uint32_t>& ready,
                                                std::atomic<bool>& start) noexcept {
            const std::uint32_t previous = ready.fetch_add(1U, std::memory_order_acq_rel);
            if (previous == 1U) {
                start.store(true, std::memory_order_release);
                start.notify_all();
                return;
            }
            while (!start.load(std::memory_order_acquire)) {
                start.wait(false, std::memory_order_relaxed);
            }
        }

        [[nodiscard]] static std::string_view StatusName(const TestStatus status) noexcept {
            switch (status) {
                case TestStatus::Pass: return "PASS";
                case TestStatus::Fail: return "FAIL";
                case TestStatus::Blocked: return "BLOCKED";
                default: return "UNKNOWN";
            }
        }

        [[nodiscard]] static TestCaseResult MakeResult(const bool passed,
                                                        std::string success_message,
                                                        std::string failure_message) {
            return {"", "", passed ? TestStatus::Pass : TestStatus::Fail,
                    passed ? std::move(success_message) : std::move(failure_message)};
        }

        [[nodiscard]] static TestCaseResult Pass(std::string message) {
            return {"", "", TestStatus::Pass, std::move(message)};
        }

        [[nodiscard]] static TestCaseResult Fail(std::string message) {
            return {"", "", TestStatus::Fail, std::move(message)};
        }

        [[nodiscard]] static TestCaseResult Blocked(std::string message) {
            return {"", "", TestStatus::Blocked, std::move(message)};
        }
    };

    [[nodiscard]] inline ValidationSummary RunValidationSuite(std::ostream& output = std::cout) {
        return WinTaskValidator::RunValidationSuite(output);
    }
} // namespace wintask
