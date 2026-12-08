/*
 * WinTaskUtilities.hpp
 * Shared, low-level utilities for WinTask. This header deliberately contains
 * only platform/timing/CPU helpers; it does not own request types, queues, or
 * scheduler policy.
 *
 * Target contract: Windows x64, Clang 23.1.5 with the MSVC STL, and C++26.
 * A small non-Windows timing/affinity compatibility layer is included solely
 * so the portable parts of the implementation can be compiled and exercised
 * in a development/CI environment that is not the target Windows machine.
 * Benchmark claims must still be produced on the specified Windows target.
 *
 * All shared implementation is inline because WinTask is intentionally a
 * single-translation-unit application with header-based components.
 */

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <bit>
#include <array>
#include <vector>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <iterator>
#include <stdexcept>
#include <string_view>
#include <type_traits>

#if defined(_WIN32)
    #include <windows.h>
    #include <winternl.h>
    #include <intrin.h>
#elif defined(__linux__)
    #include <sched.h>
    #include <pthread.h>
    #include <unistd.h>
#endif

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
    #include <immintrin.h>
#endif

namespace wintask {

    inline constexpr std::size_t kCacheLineBytes = 64;
    inline constexpr std::uint32_t kIngestorProcessor = 0;
    inline constexpr std::array<std::uint32_t, 3> kConsumerProcessors{2, 4, 6};

    struct AffinityResult final {
        bool applied{false};
        std::string detail{"not attempted"};
    };

    struct ProcessorEnvironment final {
        std::string cpu_model{"Unavailable"};
        std::uint32_t physical_cores{0};
        std::uint32_t logical_processors{0};
        std::string os_build{"Unavailable"};
    };

    class QpcClock final {
        public:
            QpcClock() { Initialize(); }

            void Initialize() {
        #if defined(_WIN32)
                LARGE_INTEGER frequency{};
                if (!::QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) {
                    throw std::runtime_error("QueryPerformanceFrequency failed or returned an invalid frequency.");
                }
                frequency_ = frequency.QuadPart;
        #else
                frequency_ = 1'000'000'000LL;
        #endif
                initialized_ = true;
            }

            [[nodiscard]] std::int64_t Now() const noexcept {
        #if defined(_WIN32)
                LARGE_INTEGER value{};
                if (!::QueryPerformanceCounter(&value)) {
                    return 0;
                }
                return value.QuadPart;
        #else
                const auto value = std::chrono::steady_clock::now().time_since_epoch();
                return std::chrono::duration_cast<std::chrono::nanoseconds>(value).count();
        #endif
            }

            [[nodiscard]] std::int64_t Frequency() const noexcept { return frequency_; }
            [[nodiscard]] bool IsInitialized() const noexcept { return initialized_; }

            [[nodiscard]] double TicksToMicroseconds(std::int64_t ticks) const noexcept {
                if (!initialized_ || frequency_ <= 0 || ticks <= 0) {
                    return 0.0;
                }
                return (static_cast<double>(ticks) * 1'000'000.0) /
                    static_cast<double>(frequency_);
            }

        private:
            std::int64_t frequency_{0};
            bool initialized_{false};
    };

    [[nodiscard]] inline AffinityResult SetCurrentThreadAffinity(const std::uint32_t logical_processor) noexcept {
        #if defined(_WIN32)
            if (logical_processor >= sizeof(DWORD_PTR) * 8U) {
                return {false, "processor index is outside the current Windows processor-group mask"};
            }
            const DWORD_PTR mask = (DWORD_PTR{1} << logical_processor);
            if (::SetThreadAffinityMask(::GetCurrentThread(), mask) == 0) {
                return {false, "SetThreadAffinityMask failed with Win32 error " +
                                std::to_string(::GetLastError())};
            }
            return {true, "thread pinned to logical processor " + std::to_string(logical_processor)};
        #elif defined(__linux__)
            if (logical_processor >= CPU_SETSIZE) {
                return {false, "processor index exceeds CPU_SETSIZE"};
            }
            cpu_set_t set;
            CPU_ZERO(&set);
            CPU_SET(logical_processor, &set);
            const int result = ::pthread_setaffinity_np(::pthread_self(), sizeof(set), &set);
            if (result != 0) {
                return {false, "pthread_setaffinity_np failed with error " + std::to_string(result)};
            }
            return {true, "thread pinned to logical processor " + std::to_string(logical_processor)};
        #else
            (void)logical_processor;
            return {false, "thread affinity is not implemented on this platform"};
        #endif
    }

    [[nodiscard]] inline bool IsAvx2Supported() noexcept {
        #if defined(_WIN32) && (defined(_M_X64) || defined(_M_IX86))
            int registers[4]{};
            __cpuid(registers, 0);
            if (registers[0] < 7) {
                return false;
            }
            __cpuid(registers, 1);
            constexpr int kOsxsaveBit = 1 << 27;
            constexpr int kAvxBit = 1 << 28;
            if ((registers[2] & (kOsxsaveBit | kAvxBit)) != (kOsxsaveBit | kAvxBit)) {
                return false;
            }
            // AVX/AVX2 instructions require OS support for saving XMM and YMM state.
            if ((_xgetbv(0) & 0x6U) != 0x6U) {
                return false;
            }
            __cpuidex(registers, 7, 0);
            return (registers[1] & (1 << 5)) != 0;
        #elif (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__))
            __builtin_cpu_init();
            return __builtin_cpu_supports("avx2");
        #else
            return false;
        #endif
    }

    [[nodiscard]] inline bool IsAvx2Compiled() noexcept {
        #if defined(__AVX2__) || defined(_M_AVX2)
            return true;
        #else
            return false;
        #endif
    }

    inline void CpuPause() noexcept {
        #if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
            _mm_pause();
        #else
            std::this_thread::yield();
        #endif
    }

    [[nodiscard]] inline ProcessorEnvironment QueryProcessorEnvironment() {
        ProcessorEnvironment result{};
        #if defined(_WIN32)
            SYSTEM_INFO system_info{};
            ::GetNativeSystemInfo(&system_info);
            result.logical_processors = ::GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
            if (result.logical_processors == 0U) {
                result.logical_processors = system_info.dwNumberOfProcessors;
            }
            DWORD topology_bytes = 0U;
            (void)::GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &topology_bytes);
            if (::GetLastError() == ERROR_INSUFFICIENT_BUFFER && topology_bytes != 0U) {
                std::vector<std::byte> topology(topology_bytes);
                auto* entry = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(topology.data());
                std::size_t offset = 0U;
                while (offset + sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX) <= topology.size()) {
                    if (entry->Size == 0U || offset + entry->Size > topology.size()) { break; }
                    if (entry->Relationship == RelationProcessorCore) { ++result.physical_cores; }
                    offset += entry->Size;
                    if (offset < topology.size()) {
                        entry = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(topology.data() + offset);
                    }
                }
            }
            if (result.physical_cores == 0U) {
                result.physical_cores = result.logical_processors;
            }
            wchar_t identifier[256]{};
            const DWORD length = ::GetEnvironmentVariableW(L"PROCESSOR_IDENTIFIER", identifier,
                                                            static_cast<DWORD>(std::size(identifier)));
            if (length > 0 && length < std::size(identifier)) {
                std::wstring wide(identifier, length);
                result.cpu_model.assign(wide.begin(), wide.end());
            }
            RTL_OSVERSIONINFOW version{};
            version.dwOSVersionInfoSize = sizeof(version);
            using RtlGetVersionFunction = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
            const auto ntdll = ::GetModuleHandleW(L"ntdll.dll");
            const auto rtl_get_version = ntdll == nullptr
                ? nullptr
                : reinterpret_cast<RtlGetVersionFunction>(::GetProcAddress(ntdll, "RtlGetVersion"));
            if (rtl_get_version != nullptr && rtl_get_version(&version) == 0) {
                result.os_build = std::to_string(version.dwMajorVersion) + "." +
                                std::to_string(version.dwMinorVersion) + "." +
                                std::to_string(version.dwBuildNumber);
            }
        #elif defined(__linux__)
            const long online = ::sysconf(_SC_NPROCESSORS_ONLN);
            result.logical_processors = online > 0 ? static_cast<std::uint32_t>(online) : 0U;
            result.physical_cores = result.logical_processors;
            if (FILE* file = std::fopen("/proc/cpuinfo", "r"); file != nullptr) {
                std::array<char, 512> line{};
                while (std::fgets(line.data(), static_cast<int>(line.size()), file) != nullptr) {
                    constexpr std::string_view key{"model name"};
                    if (std::string_view(line.data()).starts_with(key)) {
                        const char* separator = std::strchr(line.data(), ':');
                        if (separator != nullptr) {
                            const char* value = separator + 1;
                            while (*value == ' ' || *value == '\t') { ++value; }
                            result.cpu_model = value;
                            while (!result.cpu_model.empty() &&
                                (result.cpu_model.back() == '\n' || result.cpu_model.back() == '\r')) {
                                result.cpu_model.pop_back();
                            }
                        }
                        break;
                    }
                }
                std::fclose(file);
            }
            result.os_build = "Linux";
        #endif
            return result;
    }

    [[nodiscard]] inline std::string CompilerVersionString() {
        #if defined(__clang__)
            return "Clang " __clang_version__;
        #elif defined(_MSC_VER)
            return "MSVC " + std::to_string(_MSC_VER);
        #elif defined(__GNUC__)
            return "GCC " + std::to_string(__GNUC__) + "." +
                std::to_string(__GNUC_MINOR__) + "." + std::to_string(__GNUC_PATCHLEVEL__);
        #else
            return "Unknown compiler";
        #endif
    }

    [[nodiscard]] inline std::string CompilerTargetString() {
        #if defined(_M_X64)
            return "x86_64-pc-windows-msvc";
        #elif defined(__x86_64__)
            return "x86_64-unknown";
        #else
            return "Unknown target";
        #endif
    }

    [[nodiscard]] inline std::string StandardLibraryString() {
        #if defined(_MSVC_STL_VERSION)
            return "MSVC STL " + std::to_string(_MSVC_STL_VERSION);
        #elif defined(_LIBCPP_VERSION)
            return "libc++ " + std::to_string(_LIBCPP_VERSION);
        #elif defined(__GLIBCXX__)
            return "libstdc++ " + std::to_string(__GLIBCXX__);
        #else
            return "Unknown standard library";
        #endif
    }

    [[nodiscard]] inline std::string BuildConfigurationString() {
        #if defined(NDEBUG)
            return "Release";
        #else
            return "Debug";
        #endif
    }
} // namespace wintask
