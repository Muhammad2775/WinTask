/*
 * WinTaskEngine.hpp
 * Core WinTask runtime for the C++26 Windows x64 proof of concept.
 *
 * Responsibilities in this file:
 *   - exact 32-byte request representation;
 *   - three independently bounded SPSC JobQueue instances;
 *   - one 64-byte-aligned, up-front 48 MiB queue-storage allocation managed
 *     through std::pmr::monotonic_buffer_resource;
 *   - one ingestor and three dedicated, long-lived consumers;
 *   - acquire/release queue publication and reclamation;
 *   - synthetic job processing, deterministic warm-up, and terminal records.
 *
 * Queue capacities are all 524,288 slots. Each queue owns 16 MiB of slot
 * storage; the three queue allocations are carved from one reserved 48 MiB
 * block before any worker thread starts. No queue allocation occurs per job.
 *
 * This is an application-level request processor, not a Windows kernel
 * scheduler, production HTTP server, or cryptographic authentication system.
 */

#pragma once

#include "WinTaskUtilities.hpp"

#include <new>
#include <bit>
#include <span>
#include <array>
#include <vector>
#include <mutex>
#include <atomic>
#include <string>
#include <thread>
#include <limits>
#include <memory>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <exception>
#include <stdexcept>
#include <utility>
#include <type_traits>
#include <memory_resource>
#include <condition_variable>

#if defined(__AVX2__) || defined(_M_AVX2)
    #include <immintrin.h>
#endif

namespace wintask {

    inline constexpr std::size_t kQueueCapacity = 524'288;
    inline constexpr std::size_t kQueueCount = 3;
    inline constexpr std::size_t kQueueSlotBytes = 32;
    inline constexpr std::size_t kQueueBytesPerTier = kQueueCapacity * kQueueSlotBytes;
    inline constexpr std::size_t kTotalQueueBytes = kQueueCount * kQueueBytesPerTier;
    inline constexpr std::size_t kTotalQueueMiB = kTotalQueueBytes / (1024U * 1024U);
    inline constexpr std::size_t kTotalQueueSlots = kQueueCount * kQueueCapacity;

    static_assert(kQueueCapacity != 0 && std::has_single_bit(kQueueCapacity));
    static_assert(kQueueBytesPerTier == 16U * 1024U * 1024U);
    static_assert(kTotalQueueBytes == 48U * 1024U * 1024U);
    static_assert(kTotalQueueMiB == 48U);

    // JobState is stored in the low three bits of JobDescriptor::control.
    enum class JobState : std::uint8_t {
        Ready = 0,
        Running = 1,
        Yielded = 2,   // Reserved; not used by this proof of concept.
        Cancelled = 3, // Reserved; not used by this proof of concept.
        Completed = 4,
        Failed = 5
    };

    enum class JobType : std::uint8_t {
        ValidateSession = 1,
        TelemetryLog = 2,
        ComputeSign = 3
    };

    enum class PriorityClass : std::uint8_t {
        High = 0,
        Medium = 1,
        Low = 2,
        Invalid = 0xFF
    };

    inline constexpr std::uint8_t kJobStateMask = 0x07U;
    inline constexpr std::uint8_t kJobFlagMask = 0xF8U;
    // Deterministic test/fault-injection flag. It is not a security control.
    inline constexpr std::uint8_t kFlagForceSyntheticFailure = 0x08U;

    struct JobDescriptor final {
        std::uint8_t type{0};
        std::uint8_t severity{0};
        std::uint8_t urgency{0};
        std::uint8_t control{0};
        std::uint32_t job_id{0};
        std::uint64_t ingress_qpc_ticks{0};
    };

    struct JobPayload final {
        std::uint32_t user_id{0};
        std::uint32_t request_parameter{0};
        std::uint64_t session_signature{0};
    };

    struct QueueSlot final {
        JobDescriptor descriptor{};
        JobPayload payload{};
    };

    static_assert(sizeof(JobDescriptor) == 16);
    static_assert(sizeof(JobPayload) == 16);
    static_assert(sizeof(QueueSlot) == kQueueSlotBytes);
    static_assert(offsetof(JobDescriptor, type) == 0);
    static_assert(offsetof(JobDescriptor, severity) == 1);
    static_assert(offsetof(JobDescriptor, urgency) == 2);
    static_assert(offsetof(JobDescriptor, control) == 3);
    static_assert(offsetof(JobDescriptor, job_id) == 4);
    static_assert(offsetof(JobDescriptor, ingress_qpc_ticks) == 8);
    static_assert(offsetof(JobPayload, user_id) == 0);
    static_assert(offsetof(JobPayload, request_parameter) == 4);
    static_assert(offsetof(JobPayload, session_signature) == 8);
    static_assert(offsetof(QueueSlot, descriptor) == 0);
    static_assert(offsetof(QueueSlot, payload) == 16);
    static_assert(std::is_trivially_copyable_v<QueueSlot>);
    static_assert(std::is_trivially_destructible_v<QueueSlot>);

    [[nodiscard]] inline JobState GetJobState(const JobDescriptor& descriptor) noexcept {
        return static_cast<JobState>(descriptor.control & kJobStateMask);
    }

    inline void SetJobState(JobDescriptor& descriptor, const JobState state) noexcept {
        descriptor.control = static_cast<std::uint8_t>(
            (descriptor.control & kJobFlagMask) | (static_cast<std::uint8_t>(state) & kJobStateMask));
    }

    [[nodiscard]] inline std::uint8_t GetJobFlags(const JobDescriptor& descriptor) noexcept {
        return static_cast<std::uint8_t>(descriptor.control & kJobFlagMask);
    }

    [[nodiscard]] inline bool IsSupportedJobType(const std::uint8_t value) noexcept {
        return value >= static_cast<std::uint8_t>(JobType::ValidateSession) &&
            value <= static_cast<std::uint8_t>(JobType::ComputeSign);
    }

    [[nodiscard]] inline PriorityClass PriorityFromSeverity(const std::uint8_t severity) noexcept {
        if (severity == 5U) { return PriorityClass::High; }
        if (severity == 3U || severity == 4U) { return PriorityClass::Medium; }
        if (severity == 1U || severity == 2U) { return PriorityClass::Low; }
        return PriorityClass::Invalid;
    }

    [[nodiscard]] inline std::string_view PriorityName(const PriorityClass priority) noexcept {
        switch (priority) {
            case PriorityClass::High: return "High";
            case PriorityClass::Medium: return "Medium";
            case PriorityClass::Low: return "Low";
            default: return "Invalid";
        }
    }

    [[nodiscard]] inline std::string_view JobTypeName(const JobType type) noexcept {
        switch (type) {
            case JobType::ValidateSession: return "VALIDATE_SESSION";
            case JobType::TelemetryLog: return "TELEMETRY_LOG";
            case JobType::ComputeSign: return "COMPUTE_SIGN";
            default: return "UNKNOWN";
        }
    }

    [[nodiscard]] inline std::string_view JobStateName(const JobState state) noexcept {
        switch (state) {
            case JobState::Ready: return "Ready";
            case JobState::Running: return "Running";
            case JobState::Yielded: return "Yielded";
            case JobState::Cancelled: return "Cancelled";
            case JobState::Completed: return "Completed";
            case JobState::Failed: return "Failed";
            default: return "Unknown";
        }
    }

    [[nodiscard]] inline std::uint64_t RotateLeft64(const std::uint64_t value,
                                                    const unsigned int amount) noexcept {
        return std::rotl(value, static_cast<int>(amount & 63U));
    }

    // This mixer creates reproducible synthetic test input. It is deliberately
    // non-cryptographic and must never be used as an authentication primitive.
    [[nodiscard]] inline std::uint64_t MakeSyntheticSessionSignature(
        const std::uint32_t user_id, const std::uint32_t request_parameter) noexcept {
        std::uint64_t value = (static_cast<std::uint64_t>(user_id) << 32U) | request_parameter;
        value ^= 0x9E3779B97F4A7C15ULL;
        value = RotateLeft64(value * 0xBF58476D1CE4E5B9ULL, 27U);
        value ^= value >> 30U;
        value *= 0x94D049BB133111EBULL;
        value ^= value >> 31U;
        return value;
    }

    struct RequestInput final {
        std::uint32_t job_id{0};
        std::uint8_t severity{1};
        std::uint8_t urgency{0};
        JobType type{JobType::ValidateSession};
        std::uint8_t flags{0};
        std::uint32_t user_id{1};
        std::uint32_t request_parameter{1};
        std::uint64_t session_signature{0};
    };

    [[nodiscard]] inline RequestInput MakeValidRequest(
        const std::uint32_t job_id,
        const std::uint8_t severity,
        const JobType type,
        const std::uint8_t urgency = 0U,
        const std::uint32_t user_id = 1U,
        const std::uint32_t request_parameter = 1U) noexcept {
        RequestInput request{};
        request.job_id = job_id;
        request.severity = severity;
        request.urgency = urgency;
        request.type = type;
        request.user_id = user_id;
        request.request_parameter = request_parameter;
        request.session_signature = MakeSyntheticSessionSignature(user_id, request_parameter);
        return request;
    }

    struct JobHandlerResult final {
        bool succeeded{false};
        std::uint64_t value{0};
    };

    [[nodiscard]] inline JobHandlerResult ExecuteSyntheticJob(const QueueSlot& slot) noexcept {
        if ((GetJobFlags(slot.descriptor) & kFlagForceSyntheticFailure) != 0U) {
            return {false, 0U};
        }

        const auto type = static_cast<JobType>(slot.descriptor.type);
        const std::uint64_t input = slot.payload.session_signature ^
            (static_cast<std::uint64_t>(slot.payload.user_id) << 19U) ^
            slot.payload.request_parameter;

        switch (type) {
            case JobType::ValidateSession: {
                const bool valid = slot.payload.user_id != 0U &&
                    slot.payload.session_signature == MakeSyntheticSessionSignature(
                        slot.payload.user_id, slot.payload.request_parameter);
                return {valid, valid ? (input ^ 0xA0761D6478BD642FULL) : 0U};
            }
            case JobType::TelemetryLog: {
                std::uint64_t value = input ^ 0xE7037ED1A0B428DBULL;
                for (unsigned int round = 0; round < 8U; ++round) {
                    value ^= RotateLeft64(value + (0x9E3779B97F4A7C15ULL + round),
                                        11U + round);
                    value *= 0xD6E8FEB86659FD93ULL;
                }
                return {true, value};
            }
            case JobType::ComputeSign: {
                std::uint64_t value = input ^ 0x8EBC6AF09C88C6E3ULL;
                for (unsigned int round = 0; round < 12U; ++round) {
                    value = RotateLeft64(value ^ (0x589965CC75374CC3ULL * (round + 1U)),
                                        7U + round * 3U);
                    value += 0x1D8E4E27C47D124FULL ^ (value >> 17U);
                }
                return {true, value};
            }
            default:
                return {false, 0U};
        }
    }

    inline void CopyQueueSlotReference(const QueueSlot& source, QueueSlot& destination) noexcept {
        std::memcpy(&destination, &source, sizeof(QueueSlot));
    }

    [[nodiscard]] inline bool CopyQueueSlotAvx2(const QueueSlot& source, QueueSlot& destination) noexcept {
        #if defined(__AVX2__) || defined(_M_AVX2)
            const __m256i value = _mm256_loadu_si256(
                reinterpret_cast<const __m256i*>(std::addressof(source)));
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(std::addressof(destination)), value);
            return true;
        #else
            (void)source;
            (void)destination;
            return false;
        #endif
    }

    // A single queue is deliberately non-owning. Its storage is supplied by the
    // engine's up-front PMR arena or by a small aligned test fixture.
    struct alignas(kCacheLineBytes) QueueCounterLine final {
        std::atomic<std::uint64_t> value{0};
    };
    static_assert(sizeof(QueueCounterLine) == kCacheLineBytes);

    class alignas(kCacheLineBytes) JobQueue final {
    public:
        JobQueue(QueueSlot* const storage, const std::size_t capacity,
                const bool use_avx2_transfer = false,
                const std::uint64_t initial_counter = 0U)
            : storage_(storage), capacity_(capacity), mask_(capacity - 1U),
            use_avx2_transfer_(use_avx2_transfer && IsAvx2Compiled() && IsAvx2Supported()) {
            if (storage_ == nullptr) {
                throw std::invalid_argument("JobQueue requires non-null external storage.");
            }
            if (capacity_ == 0U || !std::has_single_bit(capacity_)) {
                throw std::invalid_argument("JobQueue capacity must be a non-zero power of two.");
            }
            if ((reinterpret_cast<std::uintptr_t>(storage_) % kCacheLineBytes) != 0U) {
                throw std::invalid_argument("JobQueue storage base must be 64-byte aligned.");
            }
            // The optional initial counter exists to make uint64_t rollover
            // testable. Production engine queues always start at zero.
            head_.value.store(initial_counter, std::memory_order_relaxed);
            tail_.value.store(initial_counter, std::memory_order_relaxed);
        }

        JobQueue(const JobQueue&) = delete;
        JobQueue& operator=(const JobQueue&) = delete;
        JobQueue(JobQueue&&) = delete;
        JobQueue& operator=(JobQueue&&) = delete;

        [[nodiscard]] bool TryPush(const QueueSlot& item) noexcept {
            const std::uint64_t tail = tail_.value.load(std::memory_order_relaxed);
            std::uint64_t head = head_.value.load(std::memory_order_acquire);
            std::uint64_t occupancy = tail - head; // Unsigned modular distance handles uint64_t rollover.
            if (occupancy >= capacity_) {
                // An acquire load may conservatively observe an older reclamation
                // position. Refresh once before rejecting to avoid unnecessary
                // capacity shedding when the consumer has just released a slot.
                head = head_.value.load(std::memory_order_acquire);
                occupancy = tail - head;
                if (occupancy >= capacity_) {
                    return false;
                }
            }

            QueueSlot& destination = storage_[static_cast<std::size_t>(tail) & mask_];
            if (!use_avx2_transfer_ || !CopyQueueSlotAvx2(item, destination)) {
                CopyQueueSlotReference(item, destination);
            }
            tail_.value.store(tail + 1U, std::memory_order_release);
            const std::uint64_t next_occupancy = occupancy + 1U;
            if (next_occupancy > peak_occupancy_) {
                peak_occupancy_ = next_occupancy;
            }
            return true;
        }

        [[nodiscard]] bool TryPeek(QueueSlot*& item) noexcept {
            const std::uint64_t head = head_.value.load(std::memory_order_relaxed);
            const std::uint64_t tail = tail_.value.load(std::memory_order_acquire);
            if (head == tail) {
                item = nullptr;
                return false;
            }
            item = std::addressof(storage_[static_cast<std::size_t>(head) & mask_]);
            return true;
        }

        void Release() noexcept {
            const std::uint64_t head = head_.value.load(std::memory_order_relaxed);
            head_.value.store(head + 1U, std::memory_order_release);
        }

        [[nodiscard]] bool TryPop(QueueSlot& item) noexcept {
            QueueSlot* front = nullptr;
            if (!TryPeek(front)) {
                return false;
            }
            CopyQueueSlotReference(*front, item);
            Release();
            return true;
        }

        [[nodiscard]] std::size_t Capacity() const noexcept { return capacity_; }

        [[nodiscard]] std::uint64_t Occupancy() const noexcept {
            const std::uint64_t head = head_.value.load(std::memory_order_acquire);
            const std::uint64_t tail = tail_.value.load(std::memory_order_acquire);
            // Counter subtraction is intentionally unsigned. The queue remains
            // correct when the monotonically increasing counters wrap at 2^64.
            return std::min<std::uint64_t>(tail - head, capacity_);
        }

        [[nodiscard]] bool Empty() const noexcept { return Occupancy() == 0U; }
        [[nodiscard]] std::uint64_t PeakOccupancy() const noexcept { return peak_occupancy_; }
        [[nodiscard]] bool UsesAvx2Transfer() const noexcept { return use_avx2_transfer_; }

        // Called only between fully drained batches, while no producer/consumer is
        // touching the queue. Head/tail remain monotonic; only the peak is reset.
        void ResetPeakOccupancy() noexcept { peak_occupancy_ = 0U; }

    private:
        QueueSlot* storage_{nullptr};
        std::size_t capacity_{0};
        std::size_t mask_{0};
        QueueCounterLine head_{};
        QueueCounterLine tail_{};
        std::uint64_t peak_occupancy_{0}; // Producer-owned; read after batch drain.
        bool use_avx2_transfer_{false};
    };

    static_assert(alignof(JobQueue) >= kCacheLineBytes);
    static_assert(sizeof(QueueCounterLine) == kCacheLineBytes);

    class AlignedMemoryBlock final {
    public:
        explicit AlignedMemoryBlock(const std::size_t bytes) : bytes_(bytes) {
            if (bytes_ == 0U) {
                throw std::invalid_argument("AlignedMemoryBlock cannot have zero bytes.");
            }
            data_ = static_cast<std::byte*>(::operator new(bytes_, std::align_val_t{kCacheLineBytes}));
        }

        ~AlignedMemoryBlock() {
            if (data_ != nullptr) {
                ::operator delete(data_, std::align_val_t{kCacheLineBytes});
            }
        }

        AlignedMemoryBlock(const AlignedMemoryBlock&) = delete;
        AlignedMemoryBlock& operator=(const AlignedMemoryBlock&) = delete;

        [[nodiscard]] std::byte* Data() noexcept { return data_; }
        [[nodiscard]] std::size_t Size() const noexcept { return bytes_; }

    private:
        std::byte* data_{nullptr};
        std::size_t bytes_{0};
    };

    class QueueMemoryArena final {
    public:
        explicit QueueMemoryArena(const std::size_t bytes = kTotalQueueBytes)
            : block_(bytes), resource_(block_.Data(), block_.Size(),
                                    std::pmr::null_memory_resource()) {
            if ((reinterpret_cast<std::uintptr_t>(block_.Data()) % kCacheLineBytes) != 0U) {
                throw std::runtime_error("Queue arena allocation is not 64-byte aligned.");
            }
        }

        QueueMemoryArena(const QueueMemoryArena&) = delete;
        QueueMemoryArena& operator=(const QueueMemoryArena&) = delete;

        [[nodiscard]] QueueSlot* AllocateQueueSlots(const std::size_t count) {
            if (count == 0U || count > std::numeric_limits<std::size_t>::max() / sizeof(QueueSlot)) {
                throw std::invalid_argument("Invalid queue slot allocation size.");
            }
            const std::size_t bytes = count * sizeof(QueueSlot);
            void* const memory = resource_.allocate(bytes, kCacheLineBytes);
            if ((reinterpret_cast<std::uintptr_t>(memory) % kCacheLineBytes) != 0U) {
                throw std::runtime_error("PMR queue allocation lost 64-byte alignment.");
            }
            auto* const slots = static_cast<QueueSlot*>(memory);
            std::uninitialized_value_construct_n(slots, count);
            allocated_bytes_ += bytes;
            return slots;
        }

        [[nodiscard]] std::size_t AllocatedBytes() const noexcept { return allocated_bytes_; }
        [[nodiscard]] std::size_t ReservedBytes() const noexcept { return block_.Size(); }

    private:
        // Declaration order is intentional: resource_ is destroyed before block_.
        AlignedMemoryBlock block_;
        std::pmr::monotonic_buffer_resource resource_;
        std::size_t allocated_bytes_{0};
    };

    struct QueueRunCounters final {
        std::uint64_t valid_requests_offered{0};
        std::uint64_t accepted{0};
        std::uint64_t completed{0};
        std::uint64_t failed{0};
        std::uint64_t capacity_rejected{0};
        std::uint64_t peak_occupancy{0};
    };

    struct RunCounters final {
        std::uint64_t requests_offered{0};
        std::uint64_t valid_requests_offered{0};
        std::uint64_t invalid_requests{0};
        std::uint64_t accepted{0};
        std::uint64_t completed{0};
        std::uint64_t failed{0};
        std::uint64_t capacity_rejected{0};
        std::array<QueueRunCounters, kQueueCount> queues{};
    };

    struct RunTiming final {
        std::int64_t first_offer_qpc{0};
        std::int64_t last_offer_qpc{0};
        std::int64_t final_terminal_qpc{0};
        double ingestion_duration_microseconds{0.0};
        double drain_duration_microseconds{0.0};
        double total_run_duration_microseconds{0.0};
        double measurement_duration_microseconds{0.0};
    };

    struct TerminalRecord final {
        std::uint32_t job_id{0};
        PriorityClass priority{PriorityClass::Invalid};
        std::uint8_t severity{0};
        std::uint8_t urgency{0};
        JobType type{JobType::ValidateSession};
        JobState status{JobState::Failed};
        std::int64_t ingress_qpc{0};
        std::int64_t completion_qpc{0};
        std::uint64_t handler_result{0};
    };

    struct EngineRunResult final {
        RunCounters counters{};
        RunTiming timing{};
        std::array<std::vector<TerminalRecord>, kQueueCount> records{};
        bool complete{false};
        bool affinity_ok{true};
        std::string diagnostic{};
    };

    struct EngineOptions final {
        #if defined(_WIN32)
            bool apply_affinity{true};
        #else
            bool apply_affinity{false};
        #endif
            bool request_avx2_transfer{true};
    };

    class WinTaskEngine final {
    public:
        explicit WinTaskEngine(const EngineOptions options = {})
            : options_(options), arena_(kTotalQueueBytes),
            high_queue_(arena_.AllocateQueueSlots(kQueueCapacity), kQueueCapacity,
                        options.request_avx2_transfer && CanUseAvx2Transfer()),
            medium_queue_(arena_.AllocateQueueSlots(kQueueCapacity), kQueueCapacity,
                            options.request_avx2_transfer && CanUseAvx2Transfer()),
            low_queue_(arena_.AllocateQueueSlots(kQueueCapacity), kQueueCapacity,
                        options.request_avx2_transfer && CanUseAvx2Transfer()) {
            if (arena_.AllocatedBytes() != kTotalQueueBytes ||
                arena_.ReservedBytes() != kTotalQueueBytes) {
                throw std::runtime_error("The three queue stores were not fully allocated from the 48 MiB arena.");
            }
        }

        ~WinTaskEngine() {StopWorkers();}
        WinTaskEngine(const WinTaskEngine&) = delete;
        WinTaskEngine& operator=(const WinTaskEngine&) = delete;
        WinTaskEngine(WinTaskEngine&&) = delete;
        WinTaskEngine& operator=(WinTaskEngine&&) = delete;

        [[nodiscard]] bool StartWorkers(std::string* const error = nullptr) {
            if (started_) {
                return true;
            }
            stop_requested_.store(false, std::memory_order_relaxed);
            startup_ready_.store(0U, std::memory_order_relaxed);
            startup_error_.clear();
            try {
                ingestor_thread_ = std::thread([this] { IngestorMain(); });
                for (std::size_t index = 0; index < kQueueCount; ++index) {
                    consumer_threads_[index] = std::thread([this, index] { ConsumerMain(index); });
                }
            } catch (const std::exception& exception) {
                StopWorkers();
                if (error != nullptr) { *error = exception.what(); }
                return false;
            }

            for (;;) {
                const std::uint32_t ready = startup_ready_.load(std::memory_order_acquire);
                if (ready == kQueueCount + 1U) { break; }
                startup_ready_.wait(ready, std::memory_order_relaxed);
            }
            std::string startup_error;
            {
                std::lock_guard lock(startup_mutex_);
                startup_error = startup_error_;
            }
            if (!startup_error.empty()) {
                StopWorkers();
                if (error != nullptr) { *error = startup_error; }
                return false;
            }
            started_ = true;
            return true;
        }

        // Runs a fixed warm-up batch through the actual ingestor, SPSC queues and
        // all three consumer threads. It completes before RunBatch begins timing.
        [[nodiscard]] bool WarmUp(std::string* const error = nullptr) {
            if (warmed_) {
                return true;
            }
            if (!StartWorkers(error)) {
                return false;
            }

            std::array<RequestInput, 36> warmup{};
            constexpr std::array<std::uint8_t, 3> severities{5U, 3U, 1U};
            constexpr std::array<JobType, 3> job_types{
                JobType::ValidateSession, JobType::TelemetryLog, JobType::ComputeSign};
            std::uint32_t identifier = 1U;
            std::size_t offset = 0U;
            for (const auto severity : severities) {
                for (const auto type : job_types) {
                    for (unsigned int repeat = 0; repeat < 4U; ++repeat) {
                        warmup[offset] = MakeValidRequest(identifier++, severity, type,
                                                        static_cast<std::uint8_t>(repeat));
                        ++offset;
                    }
                }
            }
            const EngineRunResult result = DispatchBatch(warmup, false);
            if (!result.complete) {
                if (error != nullptr) { *error = "Worker warm-up did not drain successfully."; }
                return false;
            }
            warmed_ = true;
            return true;
        }

        [[nodiscard]] EngineRunResult RunBatch(const std::span<const RequestInput> requests,
                                                const bool collect_terminal_records = true) {
            std::string error;
            if (!WarmUp(&error)) {
                EngineRunResult result{};
                result.complete = false;
                result.diagnostic = error;
                return result;
            }
            return DispatchBatch(requests, collect_terminal_records);
        }

        void Shutdown() noexcept { StopWorkers(); }

        [[nodiscard]] bool IsStarted() const noexcept { return started_; }
        [[nodiscard]] bool IsWarmedUp() const noexcept { return warmed_; }
        [[nodiscard]] std::size_t QueueCapacity() const noexcept { return kQueueCapacity; }
        [[nodiscard]] std::size_t QueueStorageBytes() const noexcept { return arena_.AllocatedBytes(); }
        [[nodiscard]] bool Avx2TransferEnabled() const noexcept {
            return high_queue_.UsesAvx2Transfer() && medium_queue_.UsesAvx2Transfer() &&
                low_queue_.UsesAvx2Transfer();
        }
        [[nodiscard]] std::int64_t QpcFrequency() const noexcept { return clock_.Frequency(); }
        [[nodiscard]] std::array<AffinityResult, kQueueCount + 1U> AffinityResults() const {
            return affinity_results_;
        }

    private:
        struct IngestCounters final {
            std::uint64_t offered{0};
            std::uint64_t valid{0};
            std::uint64_t invalid{0};
            std::uint64_t accepted{0};
            std::uint64_t capacity_rejected{0};
            std::array<QueueRunCounters, kQueueCount> queues{};
        };

        struct alignas(kCacheLineBytes) ConsumerState final {
            std::uint64_t completed{0};
            std::uint64_t failed{0};
            std::int64_t max_terminal_qpc{0};
            std::vector<TerminalRecord> records{};
        };

        struct BatchCommand final {
            const RequestInput* data{nullptr};
            std::size_t count{0};
            std::uint64_t epoch{0};
        };

        [[nodiscard]] static bool CanUseAvx2Transfer() noexcept {
            return IsAvx2Compiled() && IsAvx2Supported();
        }

        [[nodiscard]] JobQueue& QueueAt(const std::size_t index) noexcept {
            switch (index) {
                case 0: return high_queue_;
                case 1: return medium_queue_;
                default: return low_queue_;
            }
        }

        void NotifyThreadStarted(const std::size_t index, const std::uint32_t processor) {
            if (options_.apply_affinity) {
                affinity_results_[index] = SetCurrentThreadAffinity(processor);
                if (!affinity_results_[index].applied) {
                    std::lock_guard lock(startup_mutex_);
                    if (startup_error_.empty()) {
                        startup_error_ = "Affinity setup failed for " +
                            std::string(index == 0U ? "ingestor" : PriorityName(
                                static_cast<PriorityClass>(index - 1U))) + ": " +
                            affinity_results_[index].detail;
                    }
                }
            } else {
                affinity_results_[index] = {true, "affinity disabled for this non-target verification run"};
            }
            startup_ready_.fetch_add(1U, std::memory_order_release);
            startup_ready_.notify_all();
        }

        void IngestorMain() {
            NotifyThreadStarted(0U, kIngestorProcessor);
            for (;;) {
                BatchCommand command{};
                {
                    std::unique_lock lock(dispatch_mutex_);
                    dispatch_cv_.wait(lock, [this] {
                        return command_pending_ || stop_requested_.load(std::memory_order_acquire);
                    });
                    if (stop_requested_.load(std::memory_order_acquire) && !command_pending_) {
                        return;
                    }
                    command = pending_command_;
                    command_pending_ = false;
                }

                first_offer_qpc_ = 0;
                last_offer_qpc_ = 0;
                for (std::size_t index = 0; index < command.count; ++index) {
                    const RequestInput& input = command.data[index];
                    const std::int64_t ingress_qpc = clock_.Now();
                    if (ingest_counters_.offered == 0U) {
                        first_offer_qpc_ = ingress_qpc;
                    }
                    last_offer_qpc_ = ingress_qpc;
                    ++ingest_counters_.offered;

                    const PriorityClass priority = PriorityFromSeverity(input.severity);
                    const auto raw_type = static_cast<std::uint8_t>(input.type);
                    if (priority == PriorityClass::Invalid || !IsSupportedJobType(raw_type)) {
                        ++ingest_counters_.invalid;
                        continue;
                    }

                    const std::size_t queue_index = static_cast<std::size_t>(priority);
                    ++ingest_counters_.valid;
                    ++ingest_counters_.queues[queue_index].valid_requests_offered;

                    QueueSlot slot{};
                    slot.descriptor.type = raw_type;
                    slot.descriptor.severity = input.severity;
                    slot.descriptor.urgency = input.urgency;
                    slot.descriptor.control = static_cast<std::uint8_t>(input.flags & kJobFlagMask);
                    SetJobState(slot.descriptor, JobState::Ready);
                    slot.descriptor.job_id = input.job_id;
                    slot.descriptor.ingress_qpc_ticks = static_cast<std::uint64_t>(ingress_qpc);
                    slot.payload.user_id = input.user_id;
                    slot.payload.request_parameter = input.request_parameter;
                    slot.payload.session_signature = input.session_signature;

                    if (QueueAt(queue_index).TryPush(slot)) {
                        ++ingest_counters_.accepted;
                        ++ingest_counters_.queues[queue_index].accepted;
                    } else {
                        ++ingest_counters_.capacity_rejected;
                        ++ingest_counters_.queues[queue_index].capacity_rejected;
                    }
                }

                ingestion_done_epoch_.store(command.epoch, std::memory_order_release);
                ingestion_done_epoch_.notify_all();
            }
        }

        void ConsumerMain(const std::size_t queue_index) {
            NotifyThreadStarted(queue_index + 1U, kConsumerProcessors[queue_index]);
            std::uint64_t observed_epoch = 0U;
            JobQueue& queue = QueueAt(queue_index);
            ConsumerState& state = consumer_states_[queue_index];

            for (;;) {
                const std::uint64_t epoch = batch_epoch_.load(std::memory_order_acquire);
                if (epoch == observed_epoch) {
                    if (stop_requested_.load(std::memory_order_acquire)) {
                        return;
                    }
                    batch_epoch_.wait(epoch, std::memory_order_relaxed);
                    continue;
                }
                observed_epoch = epoch;
                if (stop_requested_.load(std::memory_order_acquire)) {
                    return;
                }

                for (;;) {
                    QueueSlot* slot = nullptr;
                    bool available = queue.TryPeek(slot);
                    if (!available) {
                        if (ingestion_done_epoch_.load(std::memory_order_acquire) != epoch) {
                            CpuPause();
                            continue;
                        }
                        // The producer's done-store is sequenced after every tail
                        // publication. Re-read the queue after acquiring that done
                        // epoch so an earlier stale empty observation cannot drop
                        // the final published slot.
                        available = queue.TryPeek(slot);
                        if (!available) {
                            break;
                        }
                    }

                    SetJobState(slot->descriptor, JobState::Running);
                    const JobHandlerResult handler_result = ExecuteSyntheticJob(*slot);
                    const std::int64_t completion_qpc = clock_.Now();
                    const JobState terminal_state = handler_result.succeeded
                        ? JobState::Completed : JobState::Failed;
                    SetJobState(slot->descriptor, terminal_state);

                    if (handler_result.succeeded) {
                        ++state.completed;
                    } else {
                        ++state.failed;
                    }
                    if (completion_qpc > state.max_terminal_qpc) {
                        state.max_terminal_qpc = completion_qpc;
                    }

                    if (batch_collect_records_) {
                        TerminalRecord record{};
                        record.job_id = slot->descriptor.job_id;
                        record.priority = static_cast<PriorityClass>(queue_index);
                        record.severity = slot->descriptor.severity;
                        record.urgency = slot->descriptor.urgency;
                        record.type = static_cast<JobType>(slot->descriptor.type);
                        record.status = terminal_state;
                        record.ingress_qpc = static_cast<std::int64_t>(
                            slot->descriptor.ingress_qpc_ticks);
                        record.completion_qpc = completion_qpc;
                        record.handler_result = handler_result.value;
                        state.records.push_back(record);
                    }

                    // Reclamation occurs only after terminal state and any
                    // diagnostic record have been committed.
                    queue.Release();
                }

                const std::uint32_t finished = consumers_finished_.fetch_add(
                    1U, std::memory_order_acq_rel) + 1U;
                if (finished == kQueueCount) {
                    completed_epoch_.store(epoch, std::memory_order_release);
                    completed_epoch_.notify_all();
                }
            }
        }

        [[nodiscard]] EngineRunResult DispatchBatch(
            const std::span<const RequestInput> requests,
            const bool collect_terminal_records) {
            if (!started_) {
                EngineRunResult failed_result{};
                failed_result.diagnostic = "Worker threads have not been started.";
                return failed_result;
            }
            if (requests.size() > std::numeric_limits<std::uint32_t>::max()) {
                EngineRunResult failed_result{};
                failed_result.diagnostic = "A single batch cannot exceed the 32-bit JobID domain.";
                return failed_result;
            }

            ingest_counters_ = {};
            consumers_finished_.store(0U, std::memory_order_relaxed);
            std::array<std::size_t, kQueueCount> expected_records{};
            if (collect_terminal_records) {
                for (const RequestInput& input : requests) {
                    const PriorityClass priority = PriorityFromSeverity(input.severity);
                    if (priority != PriorityClass::Invalid &&
                        IsSupportedJobType(static_cast<std::uint8_t>(input.type))) {
                        ++expected_records[static_cast<std::size_t>(priority)];
                    }
                }
            }
            for (std::size_t index = 0; index < kQueueCount; ++index) {
                consumer_states_[index].completed = 0U;
                consumer_states_[index].failed = 0U;
                consumer_states_[index].max_terminal_qpc = 0;
                consumer_states_[index].records.clear();
                if (collect_terminal_records) {
                    consumer_states_[index].records.reserve(expected_records[index]);
                }
                QueueAt(index).ResetPeakOccupancy();
            }

            const std::uint64_t epoch = ++next_epoch_;
            batch_collect_records_ = collect_terminal_records;
            {
                std::lock_guard lock(dispatch_mutex_);
                pending_command_ = {requests.data(), requests.size(), epoch};
                command_pending_ = true;
            }

            batch_epoch_.store(epoch, std::memory_order_release);
            batch_epoch_.notify_all();
            dispatch_cv_.notify_one();

            for (;;) {
                const std::uint64_t completed = completed_epoch_.load(std::memory_order_acquire);
                if (completed == epoch) { break; }
                completed_epoch_.wait(completed, std::memory_order_relaxed);
            }

            EngineRunResult result{};
            result.counters.requests_offered = ingest_counters_.offered;
            result.counters.valid_requests_offered = ingest_counters_.valid;
            result.counters.invalid_requests = ingest_counters_.invalid;
            result.counters.accepted = ingest_counters_.accepted;
            result.counters.capacity_rejected = ingest_counters_.capacity_rejected;

            for (std::size_t index = 0; index < kQueueCount; ++index) {
                QueueRunCounters& queue_counters = result.counters.queues[index];
                queue_counters.valid_requests_offered =
                    ingest_counters_.queues[index].valid_requests_offered;
                queue_counters.accepted = ingest_counters_.queues[index].accepted;
                queue_counters.capacity_rejected =
                    ingest_counters_.queues[index].capacity_rejected;
                queue_counters.completed = consumer_states_[index].completed;
                queue_counters.failed = consumer_states_[index].failed;
                queue_counters.peak_occupancy = QueueAt(index).PeakOccupancy();
                result.counters.completed += queue_counters.completed;
                result.counters.failed += queue_counters.failed;
                if (collect_terminal_records) {
                    result.records[index] = std::move(consumer_states_[index].records);
                }
            }

            result.timing.first_offer_qpc = first_offer_qpc_;
            result.timing.last_offer_qpc = last_offer_qpc_;
            result.timing.final_terminal_qpc = std::max({
                consumer_states_[0].max_terminal_qpc,
                consumer_states_[1].max_terminal_qpc,
                consumer_states_[2].max_terminal_qpc});
            if (result.counters.requests_offered != 0U && first_offer_qpc_ > 0 && last_offer_qpc_ >= first_offer_qpc_) {
                result.timing.ingestion_duration_microseconds =
                    clock_.TicksToMicroseconds(last_offer_qpc_ - first_offer_qpc_);
                const std::int64_t run_end = std::max(last_offer_qpc_, result.timing.final_terminal_qpc);
                result.timing.total_run_duration_microseconds =
                    clock_.TicksToMicroseconds(run_end - first_offer_qpc_);
                result.timing.drain_duration_microseconds =
                    result.timing.final_terminal_qpc > last_offer_qpc_
                        ? clock_.TicksToMicroseconds(result.timing.final_terminal_qpc - last_offer_qpc_)
                        : 0.0;
                result.timing.measurement_duration_microseconds =
                    result.timing.total_run_duration_microseconds;
            }

            result.affinity_ok = true;
            if (options_.apply_affinity) {
                for (const auto& affinity : affinity_results_) {
                    result.affinity_ok = result.affinity_ok && affinity.applied;
                }
            }
            result.complete =
                result.counters.valid_requests_offered ==
                    result.counters.accepted + result.counters.capacity_rejected &&
                result.counters.accepted == result.counters.completed + result.counters.failed &&
                result.counters.requests_offered ==
                    result.counters.valid_requests_offered + result.counters.invalid_requests &&
                result.affinity_ok;
            if (!result.complete) {
                result.diagnostic = "Run accounting or worker-affinity validation did not reconcile.";
            }
            return result;
        }

        void StopWorkers() noexcept {
            if (!ingestor_thread_.joinable() &&
                std::none_of(consumer_threads_.begin(), consumer_threads_.end(),
                            [](const std::thread& thread) { return thread.joinable(); })) {
                started_ = false;
                return;
            }
            {
                std::lock_guard lock(dispatch_mutex_);
                stop_requested_.store(true, std::memory_order_release);
            }
            batch_epoch_.fetch_add(1U, std::memory_order_release);
            batch_epoch_.notify_all();
            dispatch_cv_.notify_all();
            for (std::thread& thread : consumer_threads_) {
                if (thread.joinable()) { thread.join(); }
            }
            if (ingestor_thread_.joinable()) { ingestor_thread_.join(); }
            started_ = false;
        }

        EngineOptions options_{};
        QpcClock clock_{};
        QueueMemoryArena arena_;
        JobQueue high_queue_;
        JobQueue medium_queue_;
        JobQueue low_queue_;

        std::thread ingestor_thread_{};
        std::array<std::thread, kQueueCount> consumer_threads_{};
        std::array<ConsumerState, kQueueCount> consumer_states_{};
        std::array<AffinityResult, kQueueCount + 1U> affinity_results_{};

        IngestCounters ingest_counters_{}; // Ingestor-owned during a batch.
        std::int64_t first_offer_qpc_{0};  // Ingestor-owned during a batch.
        std::int64_t last_offer_qpc_{0};   // Ingestor-owned during a batch.

        // Each cross-thread coordination counter owns a cache line. These values
        // are touched at batch/thread boundaries rather than per request, but
        // separating them avoids false sharing between independent wait domains.
        alignas(kCacheLineBytes) std::atomic<bool> stop_requested_{false};
        alignas(kCacheLineBytes) std::atomic<std::uint32_t> startup_ready_{0};
        alignas(kCacheLineBytes) std::atomic<std::uint64_t> batch_epoch_{0};
        alignas(kCacheLineBytes) std::atomic<std::uint64_t> ingestion_done_epoch_{0};
        alignas(kCacheLineBytes) std::atomic<std::uint32_t> consumers_finished_{0};
        alignas(kCacheLineBytes) std::atomic<std::uint64_t> completed_epoch_{0};
        std::uint64_t next_epoch_{0};
        bool batch_collect_records_{false}; // Published by batch_epoch_ release/acquire.
        bool started_{false};
        bool warmed_{false};

        std::mutex startup_mutex_{}; // Protects startup_error_ from concurrent failure reports.
        std::string startup_error_{};
        std::mutex dispatch_mutex_{};
        std::condition_variable dispatch_cv_{};
        BatchCommand pending_command_{};
        bool command_pending_{false};
    };
} // namespace wintask
