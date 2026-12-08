/*
 * WinTaskBenchmark.hpp
 * Workload generation, benchmark orchestration, environment capture and the
 * two C++ CSV exports for WinTask. This file does not implement queue mechanics
 * or worker execution; those remain in WinTaskEngine.hpp.
 *
 * The benchmark prebuilds its request vector, starts and warms the four worker
 * threads, then measures only the batch processing run. Terminal CSV rows are
 * written after every accepted job has reached a terminal state and all worker
 * threads are idle. No CSV formatting, filesystem operation, or Python work is
 * performed by the request-processing hot path.
 *
 * Build baseline: C++26, Windows x64, Clang 23.1.5 + MSVC STL, AVX2 enabled for
 * the optional 32-byte transfer experiment.
 */

#pragma once

#include "WinTaskEngine.hpp"

#include <array>
#include <cmath>
#include <vector>
#include <atomic>
#include <chrono>
#include <string>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <algorithm>
#include <limits>
#include <optional>
#include <sstream>
#include <string_view>
#include <system_error>
#include <filesystem>

namespace wintask {

    inline constexpr std::size_t kDefaultBenchmarkRequestCount = 1'000'000;

    struct BenchmarkOptions final {
        std::size_t request_count{kDefaultBenchmarkRequestCount};
        std::uint64_t seed{0xD1B54A32D192ED03ULL};
        std::string workload_profile{"Baseline-Mixed"};
        std::filesystem::path results_path{"BenchmarkResults.csv"};
        std::filesystem::path summary_path{"BenchmarkSummary.csv"};
    };

    struct VisualizerFixtureResult final {
        bool available{false};
        bool passed{false};
        std::string message{};
    };

    class WorkloadGenerator final {
    public:
        explicit WorkloadGenerator(const std::uint64_t seed) : state_(seed == 0U ? 1U : seed) {}

        [[nodiscard]] std::uint64_t Next() noexcept {
            state_ ^= state_ >> 12U;
            state_ ^= state_ << 25U;
            state_ ^= state_ >> 27U;
            return state_ * 0x2545F4914F6CDD1DULL;
        }

        [[nodiscard]] std::vector<RequestInput> Generate(const std::size_t count) {
            std::vector<RequestInput> requests;
            requests.reserve(count);
            for (std::size_t index = 0; index < count; ++index) {
                const std::uint64_t random = Next();
                const std::uint8_t severity = static_cast<std::uint8_t>((random % 5U) + 1U);
                const auto type = static_cast<JobType>(
                    static_cast<std::uint8_t>((random >> 8U) % 3U) + 1U);
                const std::uint32_t user_id = static_cast<std::uint32_t>((random >> 16U) | 1U);
                const std::uint32_t parameter = static_cast<std::uint32_t>((random >> 32U) & 0x00FFFFFFU);
                RequestInput request = MakeValidRequest(
                    static_cast<std::uint32_t>(index + 1U), severity, type,
                    static_cast<std::uint8_t>(random >> 56U), user_id, parameter);
                requests.push_back(request);
            }
            return requests;
        }

    private:
        std::uint64_t state_{0};
    };

    [[nodiscard]] inline std::string CsvEscape(const std::string_view value) {
        bool needs_quotes = false;
        for (const char character : value) {
            if (character == ',' || character == '"' || character == '\n' || character == '\r') {
                needs_quotes = true;
                break;
            }
        }
        if (!needs_quotes) { return std::string(value); }
        std::string escaped;
        escaped.reserve(value.size() + 2U);
        escaped.push_back('"');
        for (const char character : value) {
            if (character == '"') { escaped.push_back('"'); }
            escaped.push_back(character);
        }
        escaped.push_back('"');
        return escaped;
    }

    [[nodiscard]] inline std::string MakeRunIdentifier() {
        static std::atomic<std::uint64_t> sequence{0U};
        const auto now = std::chrono::system_clock::now().time_since_epoch();
        const auto nanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
        return "WT-" + std::to_string(nanoseconds) + "-" +
            std::to_string(sequence.fetch_add(1U, std::memory_order_relaxed));
    }

    [[nodiscard]] inline double TicksToMicroseconds(const std::int64_t ticks,
                                                    const std::int64_t frequency) noexcept {
        if (ticks <= 0 || frequency <= 0) { return 0.0; }
        return (static_cast<double>(ticks) * 1'000'000.0) / static_cast<double>(frequency);
    }

    class WinTaskBenchmark final {
    public:
        [[nodiscard]] static bool RunBenchmarkSuite(const BenchmarkOptions options = {},
                                                    std::ostream& output = std::cout) {
            try {
                EngineOptions engine_options{};
    #if defined(_WIN32)
                engine_options.apply_affinity = true;
    #else
                engine_options.apply_affinity = false;
    #endif
                engine_options.request_avx2_transfer = true;

                // All input generation and its vector allocation happen before the
                // timed run. WinTaskEngine allocates all 48 MiB of queue storage
                // before it starts its worker threads.
                WorkloadGenerator generator(options.seed);
                std::vector<RequestInput> requests = generator.Generate(options.request_count);
                WinTaskEngine engine(engine_options);

                std::string warmup_error;
                if (!engine.WarmUp(&warmup_error)) {
                    output << "Benchmark blocked: worker warm-up failed: " << warmup_error << '\n';
                    return false;
                }

                const EngineRunResult result = engine.RunBatch(requests, true);
                const std::string run_id = MakeRunIdentifier();
                const std::string severity_distribution = "Uniform severity 1-5 (High 20%, Medium 40%, Low 40% expected)";
                const std::string job_distribution = "Uniform VALIDATE_SESSION/TELEMETRY_LOG/COMPUTE_SIGN";
                const ProcessorEnvironment environment = QueryProcessorEnvironment();
                const std::string avx_mode = engine.Avx2TransferEnabled() ? "AVX2-256-bit-slot-copy" : "Reference-copy";
                const std::string affinity = "Ingestor=0;High=2;Medium=4;Low=6";

                WriteResultsCsv(options.results_path, run_id, result, engine.QpcFrequency());
                WriteSummaryCsv(options.summary_path, run_id, result, engine.QpcFrequency(),
                                options.workload_profile, severity_distribution, job_distribution,
                                avx_mode, environment, affinity);

                output << "RunID: " << run_id << '\n'
                    << "RunStatus: " << (result.complete ? "Complete" : "Invalid") << '\n'
                    << "Requests offered: " << result.counters.requests_offered << '\n'
                    << "Valid requests: " << result.counters.valid_requests_offered << '\n'
                    << "Accepted: " << result.counters.accepted << '\n'
                    << "Completed: " << result.counters.completed << '\n'
                    << "Failed: " << result.counters.failed << '\n'
                    << "Invalid: " << result.counters.invalid_requests << '\n'
                    << "Capacity rejected: " << result.counters.capacity_rejected << '\n'
                    << "Measurement duration (µs): "
                    << result.timing.measurement_duration_microseconds << '\n';

                if (result.timing.measurement_duration_microseconds > 0.0) {
                    const double seconds = result.timing.measurement_duration_microseconds / 1'000'000.0;
                    const double throughput = static_cast<double>(result.counters.completed) / seconds;
                    output << "Completed throughput (requests/s): " << std::fixed
                        << std::setprecision(2) << throughput << '\n'
                        << "1,000,000 requests/s stretch target: "
                        << (throughput >= 1'000'000.0 ? "reached" : "not reached") << '\n';
                } else {
                    output << "Completed throughput: unavailable (zero/invalid measurement duration)\n";
                }
                output << "CSV files: " << options.results_path.string() << " and "
                    << options.summary_path.string() << '\n';
                if (!result.complete) {
                    output << "Run diagnostic: " << result.diagnostic << '\n';
                }
                return result.complete;
            } catch (const std::exception& exception) {
                output << "Benchmark failed: " << exception.what() << '\n';
                return false;
            }
        }

        static void WriteResultsCsv(const std::filesystem::path& path,
                                    const std::string& run_id,
                                    const EngineRunResult& result,
                                    const std::int64_t qpc_frequency) {
            std::ofstream stream(path, std::ios::binary | std::ios::trunc);
            if (!stream) {
                throw std::runtime_error("Unable to create " + path.string());
            }
            stream << "RunID,JobID,PriorityClass,Severity,JobType,Urgency,Status,"
                    "IngressElapsedMicroseconds,CompletionElapsedMicroseconds,LatencyMicroseconds\n";
            stream << std::setprecision(12);
            for (const auto& queue_records : result.records) {
                for (const TerminalRecord& record : queue_records) {
                    const double ingress = TicksToMicroseconds(
                        record.ingress_qpc - result.timing.first_offer_qpc, qpc_frequency);
                    const double completion = TicksToMicroseconds(
                        record.completion_qpc - result.timing.first_offer_qpc, qpc_frequency);
                    const double latency = TicksToMicroseconds(
                        record.completion_qpc - record.ingress_qpc, qpc_frequency);
                    stream << CsvEscape(run_id) << ','
                        << record.job_id << ','
                        << PriorityName(record.priority) << ','
                        << static_cast<unsigned int>(record.severity) << ','
                        << JobTypeName(record.type) << ','
                        << static_cast<unsigned int>(record.urgency) << ','
                        << (record.status == JobState::Completed ? "Completed" : "Failed") << ','
                        << ingress << ',' << completion << ',' << latency << '\n';
                }
            }
            stream.flush();
            if (!stream) {
                throw std::runtime_error("Failed while writing " + path.string());
            }
        }

        static void WriteSummaryCsv(const std::filesystem::path& path,
                                    const std::string& run_id,
                                    const EngineRunResult& result,
                                    const std::int64_t qpc_frequency,
                                    const std::string& workload_profile,
                                    const std::string& severity_distribution,
                                    const std::string& job_distribution,
                                    const std::string& avx2_mode,
                                    const ProcessorEnvironment& environment,
                                    const std::string& affinity_mapping) {
            std::ofstream stream(path, std::ios::binary | std::ios::trunc);
            if (!stream) {
                throw std::runtime_error("Unable to create " + path.string());
            }
            stream << "RunID,RunStatus,QueueScope,QueueCapacity,RequestsOffered,ValidRequestsOffered,"
                    "InvalidRequests,Accepted,Completed,Failed,CapacityRejected,PeakOccupancy,"
                    "IngestionDurationMicroseconds,DrainDurationMicroseconds,TotalRunDurationMicroseconds,"
                    "MeasurementDurationMicroseconds,CompletedThroughputRPS,QPCFrequencyHz,"
                    "WorkloadProfile,SeverityDistribution,JobTypeDistribution,BuildConfiguration,"
                    "AVX2Mode,CPUModel,PhysicalCoreCount,LogicalProcessorCount,WindowsBuild,"
                    "CompilerVersion,CompilerTarget,StandardLibrary,AffinityMapping\n";
            stream << std::setprecision(12);

            const std::string run_status = result.complete ? "Complete" : "Invalid";
            const double throughput = result.timing.measurement_duration_microseconds > 0.0
                ? static_cast<double>(result.counters.completed) /
                    (result.timing.measurement_duration_microseconds / 1'000'000.0)
                : 0.0;

            WriteSummaryRow(stream, run_id, run_status, "Overall", kTotalQueueSlots,
                            result.counters.requests_offered,
                            result.counters.valid_requests_offered,
                            result.counters.invalid_requests, result.counters.accepted,
                            result.counters.completed, result.counters.failed,
                            result.counters.capacity_rejected, std::nullopt, result.timing,
                            result.timing.measurement_duration_microseconds > 0.0
                                ? std::optional<double>{throughput} : std::nullopt,
                            qpc_frequency, workload_profile, severity_distribution,
                            job_distribution, avx2_mode, environment, affinity_mapping);

            constexpr std::array<std::string_view, kQueueCount> names{"High", "Medium", "Low"};
            for (std::size_t index = 0; index < kQueueCount; ++index) {
                const QueueRunCounters& queue = result.counters.queues[index];
                WriteSummaryRow(stream, run_id, run_status, names[index], kQueueCapacity,
                                queue.valid_requests_offered, queue.valid_requests_offered, 0U,
                                queue.accepted, queue.completed, queue.failed,
                                queue.capacity_rejected, queue.peak_occupancy, result.timing,
                                std::nullopt, qpc_frequency, workload_profile,
                                severity_distribution, job_distribution, avx2_mode,
                                environment, affinity_mapping);
            }
            stream.flush();
            if (!stream) {
                throw std::runtime_error("Failed while writing " + path.string());
            }
        }

        [[nodiscard]] static VisualizerFixtureResult RunVisualizerFixtureValidation(
            const std::filesystem::path& visualizer_path = "Visualizer.py") {
            VisualizerFixtureResult outcome{};
            std::error_code filesystem_error;
            std::filesystem::path script = std::filesystem::absolute(visualizer_path, filesystem_error);
            if (filesystem_error || !std::filesystem::is_regular_file(script)) {
                const auto alternative = std::filesystem::current_path() / ".." / "Visualizer.py";
                if (std::filesystem::is_regular_file(alternative)) {
                    script = std::filesystem::absolute(alternative);
                } else {
                    outcome.message = "Visualizer.py was not found beside the working directory; run the validator from the project root.";
                    return outcome;
                }
            }
            if (!PythonEnvironmentAvailable()) {
                outcome.available = false;
                outcome.message = "Python 3 with Matplotlib is unavailable; install the documented offline-visualization prerequisites before running TC-035.";
                return outcome;
            }
            outcome.available = true;

            const std::filesystem::path fixture_dir = std::filesystem::temp_directory_path() /
                ("WinTaskVisualizerFixture_" + MakeRunIdentifier());
            const auto results_path = fixture_dir / "BenchmarkResults.csv";
            const auto summary_path = fixture_dir / "BenchmarkSummary.csv";
            const auto output_dir = fixture_dir / "Visualizations";
            std::filesystem::create_directories(fixture_dir);
            try {
                constexpr std::string_view run_id{"WinTask-Percentile-Fixture"};
                WritePercentileFixture(results_path, summary_path, run_id);
                const std::string results_before = ReadWholeFile(results_path);
                const std::string summary_before = ReadWholeFile(summary_path);
                const std::string command = BuildPythonCommand(script, results_path, summary_path, output_dir);
                const int process_status = std::system(command.c_str());
                if (process_status != 0) {
                    outcome.passed = false;
                    outcome.message = "Visualizer.py exited with a non-zero status; verify Python 3 and Matplotlib availability.";
                    std::filesystem::remove_all(fixture_dir, filesystem_error);
                    return outcome;
                }
                if (ReadWholeFile(results_path) != results_before ||
                    ReadWholeFile(summary_path) != summary_before) {
                    outcome.passed = false;
                    outcome.message = "Visualizer.py modified one or both source CSV files.";
                    std::filesystem::remove_all(fixture_dir, filesystem_error);
                    return outcome;
                }

                constexpr std::array<std::string_view, 4> chart_names{
                    "QueueLatencyPercentiles.png", "LatencyDistribution.png",
                    "CompletionTimeline.png", "QueueUtilizationAndAccounting.png"};
                for (const auto chart : chart_names) {
                    const auto chart_path = output_dir / chart;
                    if (!std::filesystem::is_regular_file(chart_path) ||
                        std::filesystem::file_size(chart_path) == 0U) {
                        outcome.passed = false;
                        outcome.message = "Visualizer did not generate a non-empty " + std::string(chart);
                        std::filesystem::remove_all(fixture_dir, filesystem_error);
                        return outcome;
                    }
                }
                if (!VerifyPercentileFixture(output_dir / "LatencyPercentiles.csv", run_id)) {
                    outcome.passed = false;
                    outcome.message = "Nearest-rank P50/P90/P95/P99 fixture results did not match 50/90/95/99 µs.";
                    std::filesystem::remove_all(fixture_dir, filesystem_error);
                    return outcome;
                }

                // A second valid complete run has only Failed samples in Medium.
                // It verifies that an empty successful-service group is represented
                // by a zero sample count and blank statistics, never synthetic zeroes.
                const auto empty_dir = fixture_dir / "EmptySuccessfulSample";
                std::filesystem::create_directories(empty_dir);
                const auto empty_results = empty_dir / "BenchmarkResults.csv";
                const auto empty_summary = empty_dir / "BenchmarkSummary.csv";
                const auto empty_output = empty_dir / "Visualizations";
                constexpr std::string_view empty_run_id{"WinTask-Empty-Sample-Fixture"};
                WriteEmptySuccessfulSampleFixture(empty_results, empty_summary, empty_run_id);
                const std::string empty_results_before = ReadWholeFile(empty_results);
                const std::string empty_summary_before = ReadWholeFile(empty_summary);
                const std::string empty_command = BuildPythonCommand(
                    script, empty_results, empty_summary, empty_output);
                if (std::system(empty_command.c_str()) != 0) {
                    outcome.passed = false;
                    outcome.message = "Visualizer rejected the empty-successful-sample fixture or failed to render it.";
                    std::filesystem::remove_all(fixture_dir, filesystem_error);
                    return outcome;
                }
                if (ReadWholeFile(empty_results) != empty_results_before ||
                    ReadWholeFile(empty_summary) != empty_summary_before) {
                    outcome.passed = false;
                    outcome.message = "Visualizer modified a source CSV in the empty-sample fixture.";
                    std::filesystem::remove_all(fixture_dir, filesystem_error);
                    return outcome;
                }
                if (!VerifyEmptySuccessfulSample(empty_output / "LatencyPercentiles.csv", empty_run_id)) {
                    outcome.passed = false;
                    outcome.message = "An empty successful-sample group was not exported as count=0 with blank latency statistics.";
                    std::filesystem::remove_all(fixture_dir, filesystem_error);
                    return outcome;
                }

                // Negative fixtures verify that the visualizer rejects mismatched
                // run identities, missing schema fields, malformed numeric data,
                // and unreconciled counters instead of silently plotting them.
                const auto negative_dir = fixture_dir / "NegativeCases";
                const auto expect_rejection = [&](const std::string_view case_name,
                                                const std::string& results_text,
                                                const std::string& summary_text) {
                    const auto case_dir = negative_dir / case_name;
                    std::filesystem::create_directories(case_dir);
                    const auto bad_results = case_dir / "BenchmarkResults.csv";
                    const auto bad_summary = case_dir / "BenchmarkSummary.csv";
                    WriteWholeFile(bad_results, results_text);
                    WriteWholeFile(bad_summary, summary_text);
                    const auto bad_output = case_dir / "Visualizations";
                    const std::string command = BuildPythonCommand(
                        script, bad_results, bad_summary, bad_output) + ShellOutputDiscard();
                    return std::system(command.c_str()) != 0;
                };

                std::string mismatched_summary = summary_before;
                if (!ReplaceFirst(mismatched_summary, std::string(run_id), "WinTask-Mismatched-RunID")) {
                    throw std::runtime_error("Could not prepare the RunID mismatch fixture.");
                }
                if (!expect_rejection("RunIDMismatch", results_before, mismatched_summary)) {
                    throw std::runtime_error("Visualizer accepted CSV files with mismatched RunIDs.");
                }

                std::string missing_column_results = results_before;
                const std::size_t first_line_end = missing_column_results.find('\n');
                if (first_line_end == std::string::npos ||
                    !ReplaceFirst(missing_column_results, "LatencyMicroseconds", "Latency")) {
                    throw std::runtime_error("Could not prepare the missing-column fixture.");
                }
                if (!expect_rejection("MissingColumn", missing_column_results, summary_before)) {
                    throw std::runtime_error("Visualizer accepted a results CSV missing a required column.");
                }

                std::string malformed_numeric_results = results_before;
                const std::size_t header_end = malformed_numeric_results.find('\n');
                const std::size_t row_end = malformed_numeric_results.find('\n', header_end + 1U);
                if (header_end == std::string::npos || row_end == std::string::npos) {
                    throw std::runtime_error("Could not prepare the malformed-numeric fixture.");
                }
                const std::size_t last_comma = malformed_numeric_results.rfind(',', row_end);
                if (last_comma == std::string::npos || last_comma < header_end) {
                    throw std::runtime_error("Could not locate the latency field in the numeric fixture.");
                }
                malformed_numeric_results.replace(last_comma + 1U,
                    row_end - last_comma - 1U, "not-a-number");
                if (!expect_rejection("MalformedNumeric", malformed_numeric_results, summary_before)) {
                    throw std::runtime_error("Visualizer accepted a non-numeric latency field.");
                }

                std::string inconsistent_summary = summary_before;
                if (!ReplaceFirst(inconsistent_summary, ",300,300,0,300,300,0,0,",
                                ",300,300,0,301,300,0,0,")) {
                    throw std::runtime_error("Could not prepare the accounting-mismatch fixture.");
                }
                if (!expect_rejection("AccountingMismatch", results_before, inconsistent_summary)) {
                    throw std::runtime_error("Visualizer accepted unreconciled request accounting.");
                }

                outcome.passed = true;
                outcome.message = "Valid dual-CSV data, matching RunIDs, numeric/schema/accounting checks, source preservation, nearest-rank percentiles, empty samples, malformed-input rejection and all chart outputs passed.";
            } catch (const std::exception& exception) {
                outcome.passed = false;
                outcome.message = exception.what();
            }
            std::filesystem::remove_all(fixture_dir, filesystem_error);
            return outcome;
        }

    private:
        static void WriteSummaryRow(
            std::ostream& stream, const std::string& run_id, const std::string& run_status,
            const std::string_view scope, const std::uint64_t capacity,
            const std::uint64_t offered, const std::uint64_t valid_offered,
            const std::uint64_t invalid, const std::uint64_t accepted,
            const std::uint64_t completed, const std::uint64_t failed,
            const std::uint64_t rejected, const std::optional<std::uint64_t> peak,
            const RunTiming& timing, const std::optional<double> throughput,
            const std::int64_t qpc_frequency, const std::string& workload_profile,
            const std::string& severity_distribution, const std::string& job_distribution,
            const std::string& avx2_mode, const ProcessorEnvironment& environment,
            const std::string& affinity_mapping) {
            stream << CsvEscape(run_id) << ',' << run_status << ',' << scope << ','
                << capacity << ',' << offered << ',' << valid_offered << ','
                << invalid << ',' << accepted << ',' << completed << ',' << failed << ','
                << rejected << ',';
            if (peak.has_value()) { stream << *peak; }
            stream << ',' << timing.ingestion_duration_microseconds << ','
                << timing.drain_duration_microseconds << ','
                << timing.total_run_duration_microseconds << ','
                << timing.measurement_duration_microseconds << ',';
            if (throughput.has_value()) { stream << *throughput; }
            stream << ',' << qpc_frequency << ','
                << CsvEscape(workload_profile) << ','
                << CsvEscape(severity_distribution) << ','
                << CsvEscape(job_distribution) << ','
                << BuildConfigurationString() << ','
                << CsvEscape(avx2_mode) << ','
                << CsvEscape(environment.cpu_model) << ','
                << environment.physical_cores << ','
                << environment.logical_processors << ','
                << CsvEscape(environment.os_build) << ','
                << CsvEscape(CompilerVersionString()) << ','
                << CsvEscape(CompilerTargetString()) << ','
                << CsvEscape(StandardLibraryString()) << ','
                << CsvEscape(affinity_mapping) << '\n';
        }

        static void WritePercentileFixture(const std::filesystem::path& results_path,
                                        const std::filesystem::path& summary_path,
                                        const std::string_view run_id) {
            std::ofstream results(results_path, std::ios::binary | std::ios::trunc);
            if (!results) { throw std::runtime_error("Cannot create percentile fixture results CSV."); }
            results << "RunID,JobID,PriorityClass,Severity,JobType,Urgency,Status,"
                    "IngressElapsedMicroseconds,CompletionElapsedMicroseconds,LatencyMicroseconds\n";
            std::uint32_t job_id = 1U;
            constexpr std::array<std::string_view, 3> queues{"High", "Medium", "Low"};
            constexpr std::array<unsigned int, 3> severities{5U, 3U, 1U};
            constexpr std::array<std::string_view, 3> types{
                "VALIDATE_SESSION", "TELEMETRY_LOG", "COMPUTE_SIGN"};
            for (std::size_t queue = 0; queue < 3U; ++queue) {
                for (unsigned int sample = 1U; sample <= 100U; ++sample) {
                    const double ingress = static_cast<double>(sample * 10U);
                    const double latency = static_cast<double>(sample);
                    const double completion = ingress + latency;
                    results << run_id << ',' << job_id++ << ',' << queues[queue] << ','
                            << severities[queue] << ',' << types[(sample - 1U) % 3U] << ','
                            << (sample % 256U) << ",Completed," << ingress << ','
                            << completion << ',' << latency << '\n';
                }
            }
            results.close();
            if (!results) { throw std::runtime_error("Failed writing percentile fixture results CSV."); }

            std::ofstream summary(summary_path, std::ios::binary | std::ios::trunc);
            if (!summary) { throw std::runtime_error("Cannot create percentile fixture summary CSV."); }
            summary << "RunID,RunStatus,QueueScope,QueueCapacity,RequestsOffered,ValidRequestsOffered,"
                    "InvalidRequests,Accepted,Completed,Failed,CapacityRejected,PeakOccupancy,"
                    "IngestionDurationMicroseconds,DrainDurationMicroseconds,TotalRunDurationMicroseconds,"
                    "MeasurementDurationMicroseconds,CompletedThroughputRPS,QPCFrequencyHz,"
                    "WorkloadProfile,SeverityDistribution,JobTypeDistribution,BuildConfiguration,"
                    "AVX2Mode,CPUModel,PhysicalCoreCount,LogicalProcessorCount,WindowsBuild,"
                    "CompilerVersion,CompilerTarget,StandardLibrary,AffinityMapping\n";
            const auto write_row = [&](const std::string_view scope, const std::uint64_t capacity,
                                    const std::uint64_t offered, const std::uint64_t invalid,
                                    const std::uint64_t peak, const bool overall) {
                summary << run_id << ",Complete," << scope << ',' << capacity << ',' << offered << ','
                        << offered << ',' << invalid << "," << offered << ',' << offered
                        << ",0,0,";
                if (overall) { summary << ""; } else { summary << peak; }
                summary << ",1000,1000,2000,2000,";
                if (overall) { summary << "150000"; }
                summary << ",1000000000,Percentile-fixture,High=100;Medium=100;Low=100,"
                        "Uniform-job-types,Release,Reference-copy,Fixture-CPU,8,8,Fixture-OS,"
                        "Fixture-Compiler,x86_64-fixture,Fixture-STL,Ingestor=0;High=2;Medium=4;Low=6\n";
            };
            write_row("Overall", 1'572'864U, 300U, 0U, 0U, true);
            write_row("High", kQueueCapacity, 100U, 0U, 100U, false);
            write_row("Medium", kQueueCapacity, 100U, 0U, 100U, false);
            write_row("Low", kQueueCapacity, 100U, 0U, 100U, false);
            summary.close();
            if (!summary) { throw std::runtime_error("Failed writing percentile fixture summary CSV."); }
        }

        static void WriteEmptySuccessfulSampleFixture(
            const std::filesystem::path& results_path,
            const std::filesystem::path& summary_path,
            const std::string_view run_id) {
            std::ofstream results(results_path, std::ios::binary | std::ios::trunc);
            if (!results) { throw std::runtime_error("Cannot create empty-sample fixture results CSV."); }
            results << "RunID,JobID,PriorityClass,Severity,JobType,Urgency,Status,"
                    "IngressElapsedMicroseconds,CompletionElapsedMicroseconds,LatencyMicroseconds\n";
            std::uint32_t job_id = 1U;
            constexpr std::array<std::string_view, 3> queues{"High", "Medium", "Low"};
            constexpr std::array<unsigned int, 3> severities{5U, 3U, 1U};
            constexpr std::array<std::string_view, 3> types{
                "VALIDATE_SESSION", "TELEMETRY_LOG", "COMPUTE_SIGN"};
            for (std::size_t queue = 0; queue < 3U; ++queue) {
                for (unsigned int sample = 1U; sample <= 100U; ++sample) {
                    const double ingress = static_cast<double>(sample * 10U);
                    const double latency = static_cast<double>(sample);
                    const double completion = ingress + latency;
                    const std::string_view status = queue == 1U ? "Failed" : "Completed";
                    results << run_id << ',' << job_id++ << ',' << queues[queue] << ','
                            << severities[queue] << ',' << types[(sample - 1U) % 3U] << ','
                            << (sample % 256U) << ',' << status << ',' << ingress << ','
                            << completion << ',' << latency << '\n';
                }
            }
            results.close();
            if (!results) { throw std::runtime_error("Failed writing empty-sample fixture results CSV."); }

            std::ofstream summary(summary_path, std::ios::binary | std::ios::trunc);
            if (!summary) { throw std::runtime_error("Cannot create empty-sample fixture summary CSV."); }
            summary << "RunID,RunStatus,QueueScope,QueueCapacity,RequestsOffered,ValidRequestsOffered,"
                    "InvalidRequests,Accepted,Completed,Failed,CapacityRejected,PeakOccupancy,"
                    "IngestionDurationMicroseconds,DrainDurationMicroseconds,TotalRunDurationMicroseconds,"
                    "MeasurementDurationMicroseconds,CompletedThroughputRPS,QPCFrequencyHz,"
                    "WorkloadProfile,SeverityDistribution,JobTypeDistribution,BuildConfiguration,"
                    "AVX2Mode,CPUModel,PhysicalCoreCount,LogicalProcessorCount,WindowsBuild,"
                    "CompilerVersion,CompilerTarget,StandardLibrary,AffinityMapping\n";
            const auto write_row = [&](const std::string_view scope, const std::uint64_t capacity,
                                    const std::uint64_t offered, const std::uint64_t completed,
                                    const std::uint64_t failed, const std::uint64_t peak,
                                    const bool overall) {
                summary << run_id << ",Complete," << scope << ',' << capacity << ',' << offered << ','
                        << offered << ',' << (overall ? 0U : 0U) << ',' << offered << ','
                        << completed << ',' << failed << ",0,";
                if (overall) { summary << ""; } else { summary << peak; }
                summary << ",1000,1000,2000,2000,";
                if (overall) { summary << "100000"; }
                summary << ",1000000000,Empty-sample-fixture,High=100;Medium=100;Low=100,"
                        "Uniform-job-types,Release,Reference-copy,Fixture-CPU,8,8,Fixture-OS,"
                        "Fixture-Compiler,x86_64-fixture,Fixture-STL,Ingestor=0;High=2;Medium=4;Low=6\n";
            };
            write_row("Overall", 1'572'864U, 300U, 200U, 100U, 0U, true);
            write_row("High", kQueueCapacity, 100U, 100U, 0U, 100U, false);
            write_row("Medium", kQueueCapacity, 100U, 0U, 100U, 100U, false);
            write_row("Low", kQueueCapacity, 100U, 100U, 0U, 100U, false);
            summary.close();
            if (!summary) { throw std::runtime_error("Failed writing empty-sample fixture summary CSV."); }
        }

        static void WriteWholeFile(const std::filesystem::path& path, const std::string& content) {
            std::ofstream stream(path, std::ios::binary | std::ios::trunc);
            if (!stream) { throw std::runtime_error("Cannot create fixture file " + path.string()); }
            stream.write(content.data(), static_cast<std::streamsize>(content.size()));
            stream.flush();
            if (!stream) { throw std::runtime_error("Failed writing fixture file " + path.string()); }
        }

        [[nodiscard]] static bool ReplaceFirst(std::string& text,
                                            const std::string& search,
                                            const std::string& replacement) {
            const std::size_t position = text.find(search);
            if (position == std::string::npos) { return false; }
            text.replace(position, search.size(), replacement);
            return true;
        }

        [[nodiscard]] static bool PythonEnvironmentAvailable() {
            #if defined(_WIN32)
                const std::string command = "py -3 -c \"import matplotlib\"" + ShellOutputDiscard();
            #else
                const std::string command = "python3 -c \"import matplotlib\"" + ShellOutputDiscard();
            #endif
                return std::system(command.c_str()) == 0;
        }

        [[nodiscard]] static std::string ShellOutputDiscard() {
            #if defined(_WIN32)
                return " > NUL 2>&1";
            #else
                return " > /dev/null 2>&1";
            #endif
        }

        [[nodiscard]] static std::string ReadWholeFile(const std::filesystem::path& path) {
            std::ifstream stream(path, std::ios::binary);
            if (!stream) { throw std::runtime_error("Cannot read fixture file " + path.string()); }
            std::ostringstream buffer;
            buffer << stream.rdbuf();
            return buffer.str();
        }

        [[nodiscard]] static std::string QuoteShellArgument(const std::filesystem::path& path) {
            std::string value = path.string();
            std::string quoted{"\""};
            for (const char character : value) {
                if (character == '"') { quoted.push_back('\\'); }
                quoted.push_back(character);
            }
            quoted.push_back('"');
            return quoted;
        }

        [[nodiscard]] static std::string BuildPythonCommand(const std::filesystem::path& script, const std::filesystem::path& results, const std::filesystem::path& summary, const std::filesystem::path& output) {
            #if defined(_WIN32)
                const std::string interpreter{"py -3"};
            #else
                const std::string interpreter{"python3"};
            #endif
                return interpreter + " " + QuoteShellArgument(script) +
                    " --results " + QuoteShellArgument(results) +
                    " --summary " + QuoteShellArgument(summary) +
                    " --output-dir " + QuoteShellArgument(output);
        }

        [[nodiscard]] static std::vector<std::string> SplitSimpleCsvRow(const std::string& line) {
            std::vector<std::string> fields;
            std::size_t begin = 0U;
            for (;;) {
                const std::size_t delimiter = line.find(',', begin);
                if (delimiter == std::string::npos) {
                    fields.emplace_back(line.substr(begin));
                    break;
                }
                fields.emplace_back(line.substr(begin, delimiter - begin));
                begin = delimiter + 1U;
                if (begin == line.size()) {
                    fields.emplace_back();
                    break;
                }
            }
            for (std::string& field : fields) {
                if (!field.empty() && field.back() == '\r') { field.pop_back(); }
            }
            return fields;
        }

        [[nodiscard]] static bool VerifyPercentileFixture(
            const std::filesystem::path& path, const std::string_view run_id) {
            std::ifstream stream(path);
            if (!stream) { return false; }
            std::string line;
            if (!std::getline(stream, line)) { return false; }
            std::array<bool, 4> found{};
            while (std::getline(stream, line)) {
                const auto fields = SplitSimpleCsvRow(line);
                if (fields.size() != 10U || fields[0] != run_id) { return false; }
                std::size_t scope_index = 0U;
                if (fields[1] == "Overall") { scope_index = 0U; }
                else if (fields[1] == "High") { scope_index = 1U; }
                else if (fields[1] == "Medium") { scope_index = 2U; }
                else if (fields[1] == "Low") { scope_index = 3U; }
                else { return false; }
                const auto matches = [](const std::string& value, const double expected) {
                    try { return std::abs(std::stod(value) - expected) < 1e-9; }
                    catch (...) { return false; }
                };
                if (!matches(fields[5], 50.0) || !matches(fields[6], 90.0) ||
                    !matches(fields[7], 95.0) || !matches(fields[8], 99.0)) {
                    return false;
                }
                found[scope_index] = true;
            }
            return std::all_of(found.begin(), found.end(), [](const bool value) { return value; });
        }

        [[nodiscard]] static bool VerifyEmptySuccessfulSample(
            const std::filesystem::path& path, const std::string_view run_id) {
            std::ifstream stream(path);
            if (!stream) { return false; }
            std::string line;
            if (!std::getline(stream, line)) { return false; }
            bool found_medium = false;
            while (std::getline(stream, line)) {
                const auto fields = SplitSimpleCsvRow(line);
                if (fields.size() != 10U || fields[0] != run_id) { return false; }
                if (fields[1] == "Medium") {
                    found_medium = fields[2] == "0" && fields[3].empty() &&
                        fields[4].empty() && fields[5].empty() && fields[6].empty() &&
                        fields[7].empty() && fields[8].empty() && fields[9].empty();
                }
            }
            return found_medium;
        }
    };

    [[nodiscard]] inline bool RunBenchmarkSuite(std::ostream& output = std::cout) {
        return WinTaskBenchmark::RunBenchmarkSuite({}, output);
    }
} // namespace wintask
