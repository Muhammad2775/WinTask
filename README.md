# WinTask: A High-Performance Priority-Based Task Scheduler & Processor for Windows

WinTask is a Windows-native C++ proof-of-concept that explores high-throughput request ingestion, priority-based dispatch, bounded queue management and concurrent task processing. It models a server-oriented workload using one dedicated ingestor, three independent priority queues and three dedicated consumer threads. The project focuses on predictable resource usage, compact request representation, producer-consumer synchronization, processor affinity, cache-aware data placement, SIMD-assisted request-slot transfer experiments, overload handling and measurable request-processing performance.

Although Windows x64 is the authoritative target, the source also contains Linux-compatible paths. These were included as a general portability experiment to observe how the architecture behaves beyond its intended Windows environment. This does not change the project's primary platform or imply that all Windows-specific functionality is available on Linux.

**Performance objective:** WinTask uses **1,000,000 successfully completed requests per second** as a stretch target for a defined synthetic workload on the project machine. This target was exceeded in the recorded benchmark run; it remains a machine- and workload-specific measurement, not a guaranteed performance claim.

## Objectives

- Implement a bounded, priority-separated task-processing architecture for Windows.
- Route requests into High, Medium or Low queues based on severity.
- Use independent single-producer/single-consumer (SPSC) ring buffers with fixed capacities.
- Process each priority tier using its own dedicated consumer thread.
- Use a compact, fixed-size request representation and preallocated queue storage.
- Apply explicit load shedding when a destination queue is full.
- Measure ingress-to-terminal-completion latency and successfully completed request throughput.
- Evaluate cache placement, CPU affinity and AVX2-assisted request-slot transfer on the target machine.
- Provide separate validation and benchmarking workflows through a command-line interface.
- Export per-request results and run/queue summaries to separate CSV files.
- Use `Visualizer.py` for offline validation, queue-specific latency-percentile analysis and benchmark chart generation.

## Key Features

### Priority-separated request processing

WinTask classifies valid request severities into three priority tiers:

| Severity | Priority tier | Dedicated consumer |
|---:|---|---|
| 5 | High | High consumer |
| 3–4 | Medium | Medium consumer |
| 1–2 | Low | Low consumer |
| Outside 1–5 | Invalid | Not queued |

Each tier has its own queue and consumer. FIFO ordering is maintained within each queue. The design does not implement global preemption, cross-tier work stealing or a shared worker pool that continually selects the highest-priority request across all tiers. The `urgency` field is retained for diagnostics but does not reorder requests in this proof of concept.

### Bounded SPSC ring buffers

A single ingestor publishes requests to three independent bounded SPSC ring buffers. Each queue has exactly one producer and one assigned consumer.

| Queue | Capacity | Reserved storage |
|---|---:|---:|
| High | 524,288 slots | 16 MiB |
| Medium | 524,288 slots | 16 MiB |
| Low | 524,288 slots | 16 MiB |
| **Total** | **1,572,864 slots** | **48 MiB** |

All three queues have equal, independently reserved capacity. The unused capacity of one priority queue cannot be borrowed by another queue. Queue storage is allocated up front; the configured capacity does not grow dynamically during a run.

### Compact request representation

Each queue slot occupies exactly **32 bytes**, consisting of a 16-byte job descriptor and a 16-byte payload. Two slots therefore occupy 64 bytes under the project's cache-line layout assumption.

The descriptor contains the job type, severity, urgency, control/state flags, a 32-bit job ID and a 64-bit ingress QPC timestamp. The payload contains a 32-bit user ID, a 32-bit request parameter and a 64-bit synthetic session-signature input. Compile-time checks validate the structure sizes, member offsets and trivial-copyability requirements. The implementation uses natural structure layout rather than packing directives.

Queue backing storage and queue objects are 64-byte aligned. Each slot retains its 32-byte stride, while producer-owned and consumer-owned queue counters occupy separate 64-byte control regions.

### Concurrent processing and bounded overload behavior

The runtime uses four dedicated threads:

| Thread | Responsibility | Configured logical processor* |
|---|---|---:|
| Ingestor | Validates, timestamps, routes and publishes requests | 0 |
| High consumer | Processes the High queue | 2 |
| Medium consumer | Processes the Medium queue | 4 |
| Low consumer | Processes the Low queue | 6 |

The SPSC queues use 64-bit monotonic counters, power-of-two masking and explicit C++ acquire/release synchronization for request publication and slot reclamation. When a selected queue is full, the incoming request is rejected and counted. WinTask does not overwrite an occupied slot, borrow capacity from another tier or use a global overflow queue.

*These processor assignments are the project-machine configuration. They refer to logical processor indices and are verified at runtime; they are not universal CPU topology identifiers.*

### Synthetic workload and telemetry

The proof of concept includes three controlled job types:

- `VALIDATE_SESSION`: Deterministic synthetic session-validation work.
- `TELEMETRY_LOG`: Bounded synthetic telemetry-processing work.
- `COMPUTE_SIGN`: Deterministic bit-mixing and rotation work over a 64-bit input.

These handlers provide representative processing workloads. The session check is not cryptographic authentication, and the compute/sign transformation is not a signature algorithm. Neither provides security or authentication.

Ingress timestamps are captured using the Windows high-resolution performance counter (QPC). Its frequency is cached for conversion to fractional microseconds. The measured request latency covers ingress through the terminal outcome, including queue wait and processing. Per-consumer diagnostics storage is preallocated and isolated by consumer; CSV formatting and file output occur after accepted work has drained and consumers have terminated.

The benchmark exports `BenchmarkResults.csv`, containing per-request terminal records, and `BenchmarkSummary.csv`, containing Overall and per-queue counters, occupancy, timing and environment metadata. The offline `Visualizer.py` utility validates the two files, checks their run identity and accounting, calculates latency statistics and generates the visualization outputs. Successfully completed throughput is calculated from completed requests divided by the full measurement duration. Offered, accepted, completed, failed, invalid and capacity-rejected requests are reported separately.

## Architecture

At a conceptual level, WinTask follows this processing flow:

1. The in-process workload source presents requests to the single ingestor.
2. The ingestor validates supported request fields, captures the ingress timestamp and determines the priority tier from severity.
3. The request is published to the corresponding bounded SPSC queue.
4. The dedicated consumer for that tier observes and processes requests in FIFO order.
5. The consumer records the terminal status and its preallocated diagnostic result before releasing the queue slot.
6. After ingestion stops and accepted work drains, the benchmark collects the results and exports `BenchmarkResults.csv` and `BenchmarkSummary.csv`.
7. The user runs `Visualizer.py` manually to validate the CSV inputs, derive `LatencyPercentiles.csv` and generate the benchmark charts.

The project is an **application-level task scheduler and processor**, not a replacement for the Windows kernel scheduler. It simulates server-style request processing in-process; it does not implement a production HTTP server, external network ingress or management of arbitrary Windows processes. Any HTTP 429 terminology refers only to a simulated capacity-rejection classification, not an actual HTTP response.

## Project Structure

The project contains six C++ source files and one independent offline Python visualization script:

| File | Responsibility |
|---|---|
| `WinTask.cpp` | Sole C++ application entry point. Initializes the command-line interface and returns the application exit status. |
| `SystemInterface.hpp` | Command-line menu. Dispatches the user's selection to validation, benchmarking, full evaluation or exit. |
| `WinTaskValidator.hpp` | Contains the 40 validation cases, grouped execution, pass/fail/blocked accounting and validation summary. Exposes `RunValidationSuite()` as the validation entry point. |
| `WinTaskBenchmark.hpp` | Workload generation, benchmark orchestration, processor-affinity configuration, measurement collection, diagnostics and CSV export. Exposes `RunBenchmarkSuite()` as the benchmark entry point. |
| `WinTaskUtilities.hpp` | Shared low-level utilities, including timing, processor affinity and platform/compiler information. |
| `WinTaskEngine.hpp` | Core runtime. Contains the `WinTaskEngine`, request model, configuration, internal SPSC queue implementation, priority routing, ingestion, consumers, synthetic job handlers, synchronization, diagnostics and lifecycle responsibilities. |
| `Visualizer.py` | Independent offline Python utility. Reads the two benchmark CSV files, validates the data, calculates Overall and per-queue latency statistics, and generates CSV/PNG outputs. It runs manually after the C++ benchmark. |

The dependency direction is:

- `WinTask.cpp` initializes `SystemInterface`.
- `SystemInterface.hpp` imports the validator and benchmark interfaces.
- `WinTaskValidator.hpp` and `WinTaskBenchmark.hpp` both use the same `WinTaskEngine` implementation.
- `WinTaskEngine.hpp` uses the shared utilities it requires.
- The engine does not depend on the CLI, validator or benchmark.
- `Visualizer.py` is outside the C++ include graph and operates only on completed benchmark CSV outputs.

`WinTask.cpp` is the sole C++ translation unit. The remaining C++ files are header-based and are included through the application dependency graph. The validator and benchmark are runtime operations of the same application, not separate C++ executables. `Visualizer.py` is an independent post-run utility.

## Command-Line Interface

The command-line interface provides four options:

1. **Run Validator:** Executes the 40 documented test cases and displays the validation summary.
2. **Run Benchmark:** Executes the configured workload and exports benchmark results.
3. **Run Full Evaluation:** Runs validation first and starts the benchmark only if validation succeeds.
4. **Exit:** Terminates the application cleanly.

The interface coordinates the selected operation; request ingestion, queue management and task processing remain responsibilities of the engine.

## System Requirements

The following describes the intended Windows environment and the machine used for the recorded evaluation. It is not a claim that every listed hardware detail is a strict minimum for all builds.

| Component | Configuration |
|---|---|
| Operating system | Windows 10/11 x64 |
| Processor used for evaluation | Intel Core i5-10400F, 6 cores / 12 threads |
| Memory used for evaluation | 16 GB DDR4, 3200 MT/s, CL19 |
| Queue storage | 48 MiB reserved across the three queues, plus runtime and diagnostics memory |
| CPU instruction set | AVX2 available for the transfer experiment; runtime capability checks are performed |
| Processor topology | Must expose the configured logical processor indices 0, 2, 4 and 6 for the recorded affinity mapping |
| Offline visualization | Python 3.14 or newer and Matplotlib |

The portable non-Windows code paths are included for general architecture and compatibility testing. Windows x64 remains the authoritative target for platform-specific timing, processor affinity and final validation. A Linux run does not replace the Windows target validation; the Windows-affinity test is reported as blocked on a non-Windows host.

## Compiler and Build Environment

The authoritative Windows build environment is:

- **Compiler:** Clang 23.1.5 using the `clang-cl` frontend.
- **Compiler target:** `x86_64-pc-windows-msvc`.
- **Standard library:** Microsoft STL.
- **Build environment:** Microsoft Build Tools for Visual Studio 2026.
- **Language baseline:** C++26 (mandatory; no older-standard fallback).
- **SIMD target:** AVX2 for the 32-byte request-slot transfer experiment.

The source includes GNU-style Clang/GCC compatibility paths for non-Windows development builds. Those paths were included to exercise portability of the general architecture; they are not the authoritative Windows compiler configuration, and GCC is not the selected Windows toolchain.

## Building WinTask

Build the single `WinTask` application target using the authoritative Windows toolchain described above. The Windows build must use 64-bit `clang-cl`, the Microsoft STL and C++26 mode. The compiler configuration enables the AVX2 transfer experiment; the application also checks CPU support at runtime before selecting that path.

`WinTask.cpp` is the only C++ translation unit. The header files are included through the application dependency graph. There are no separate validator or benchmark executables, and the Python visualizer is not required to compile the C++ application.

## Running WinTask

After a successful build, launch `WinTask.exe` and select one of the four CLI options. The benchmark option generates `BenchmarkResults.csv` and `BenchmarkSummary.csv` after the workload has completed, accepted requests have drained and all consumer threads have terminated.

The **Run Full Evaluation** option executes the validator first. The benchmark starts only after all required validation cases pass. If validation fails or a required platform-dependent case is blocked, the benchmark is not treated as a successful full evaluation.

## Visualization

`Visualizer.py` is an offline analysis utility. It consumes:

- `BenchmarkResults.csv`: One terminal result record for each accepted request that reaches `Completed` or `Failed`.
- `BenchmarkSummary.csv`: Four scope rows (`Overall`, `High`, `Medium`, `Low`) containing request accounting, queue capacity/peak occupancy, run durations and environment metadata.

The script validates matching run IDs, required columns, numeric values, record counts and request-accounting consistency before producing charts. Latency statistics are calculated over successful (`Completed`) requests only. Percentiles use the nearest-rank method. A scope with no successful samples is reported as unavailable, not as zero. Failed requests remain in accounting and in the per-request terminal records, but are excluded from successful-service latency percentiles.

The script can be run from the directory containing the two input CSV files:

```powershell
python Visualizer.py
```

Input and output paths can also be specified explicitly:

```powershell
python Visualizer.py --results BenchmarkResults.csv --summary BenchmarkSummary.csv --output-dir Visualizations
```

The derived file and charts are written to `Visualizations/`:

- `LatencyPercentiles.csv`: Overall, High, Medium and Low sample counts, minimum, mean, P50, P90, P95, P99 and maximum latency in microseconds.
- `QueueLatencyPercentiles.png`: P50/P90/P95/P99 comparison by priority queue.
- `LatencyDistribution.png`: Latency distribution comparison, with outliers where practical.
- `CompletionTimeline.png`: Successful completion counts across elapsed-time windows (default bin width: 1,000 microseconds).
- `QueueUtilizationAndAccounting.png`: Peak queue occupancy/utilization and request accounting.

The completion timeline is a time-series visualization; the authoritative completed-throughput metric remains successful completions divided by the full measurement duration. Python visualization runs manually after the C++ benchmark and does not participate in the measured request-processing path.

## Validation

WinTask's validation suite contains **40 test cases** grouped by subsystem:

| Group | Coverage | Test cases | Count |
|---|---|---|---:|
| A | Structure and configuration | TC-001–TC-004 | 4 |
| B | Request ingestion and data integrity | TC-005–TC-008 | 4 |
| C | SPSC queue correctness | TC-009–TC-016 | 8 |
| D | Concurrency and lifecycle | TC-017–TC-020 | 4 |
| E | Load shedding and accounting | TC-021–TC-024 | 4 |
| F | Job handlers and request semantics | TC-025–TC-032 | 8 |
| G | Windows platform, diagnostics and visualization | TC-033–TC-035 | 3 |
| H | Performance and scalability | TC-036–TC-040 | 5 |
| **Total** | | **TC-001–TC-040** | **40** |

The final recorded Windows validation completed with:

**40 passed, 0 failed, 0 blocked.**

The suite covers request structure and offsets, queue capacity and alignment, atomic/SIMD capability checks, severity routing, invalid input rejection, request-field preservation, SPSC FIFO behavior, empty/full conditions, wraparound, publication and reclamation ordering, concurrent execution, lifecycle and shutdown, queue saturation, load shedding, accounting, synthetic handlers, urgency semantics, thread affinity, QPC timing, dual-CSV validation, offline visualization and performance workloads.

The validator warms the ingestor and all three consumers with a deterministic 36-request batch before running its cases. Standalone SPSC stress cases also use untimed warm-up records before their sequence-integrity checks.

## Benchmarking

The benchmark evaluates request volume, completed throughput, ingress-to-terminal latency, priority-distribution sensitivity and AVX2-assisted slot transfer against a correctness-equivalent reference path.

The primary throughput measure is:

**Successfully completed requests / full measurement duration in seconds.**

Offered or accepted request rate is not a substitute for successfully completed throughput. A run is considered complete only after accepted work has drained and accounting reconciles. Each completed run exports `BenchmarkResults.csv` and `BenchmarkSummary.csv`; the visualizer derives latency percentiles and charts afterwards.

### Recorded full-evaluation result

The following result was recorded from the Windows full-evaluation run:

| Metric | Result |
|---|---:|
| Run ID | `WT-1797094585855858300-3` |
| Run status | Complete |
| Build configuration | Release |
| Processor | Intel Core i5-10400F, 6 cores / 12 threads |
| Memory | 16 GB DDR4, 3200 MT/s, CL19 |
| Operating-system build | Windows 10.0.22621 |
| Compiler | Clang 23.1.5 (`clang-cl`) |
| Compiler target | `x86_64-pc-windows-msvc` |
| Standard library | MSVC STL 145 |
| C++ language mode | C++26 |
| QPC frequency | 10 MHz |
| AVX2 mode | AVX2 selected after runtime capability check |
| Processor affinity | Ingestor=0, High=2, Medium=4, Low=6 |
| Requests offered | 1,000,000 |
| Valid requests | 1,000,000 |
| Accepted | 1,000,000 |
| Completed | 1,000,000 |
| Failed / invalid / capacity rejected | 0 / 0 / 0 |
| Measurement duration | 43,931.20 µs |
| Completed throughput | **22,762,865.57 requests/second** |
| High / Medium / Low peak occupancy | 31 / 82 / 516 slots |

The run therefore exceeded the 1,000,000 completed-requests/second stretch target for this synthetic workload on the evaluated machine. This is a recorded measurement, not a universal performance guarantee.

### Recorded latency distribution

For the same full-evaluation run, the offline visualizer reported the following successful-request latency statistics:

| Scope | P50 | P90 | P95 | P99 | Mean | Maximum |
|---|---:|---:|---:|---:|---:|---:|
| Overall | 0.3 µs | 0.6 µs | 1.8 µs | 4.3 µs | 0.527 µs | 93.0 µs |
| High | 0.2 µs | 0.3 µs | 0.3 µs | 1.3 µs | 0.223 µs | 83.2 µs |
| Medium | 0.3 µs | 0.7 µs | 1.6 µs | 3.6 µs | 0.452 µs | 93.0 µs |
| Low | 0.3 µs | 1.0 µs | 3.1 µs | 8.8 µs | 0.753 µs | 86.9 µs |

These values are specific to the recorded run and machine. The QPC tick in that environment corresponded to 0.1 microseconds; a displayed 0.0-microsecond minimum can therefore represent a measured interval within the same timer tick, not the absence of processing.

### AVX2 transfer comparison

The AVX2/reference comparison verified identical 32-byte slot contents. In the recorded full-evaluation fixture, the reference copy took 270.8 µs and the AVX2 copy took 278.5 µs for the same 4,096-slot × 100-copy workload. The AVX2 path was therefore slightly slower in that microbenchmark. WinTask treats this as an experiment and does not claim that AVX2 improves performance in this workload.

## Current Limitations

- The three queue capacities are fixed, equal and independently reserved; capacity cannot be borrowed between priority tiers.
- Each priority tier has one dedicated consumer. Consumers do not steal work from other tiers.
- Priority selection occurs through severity classification and dedicated queues; there is no global preemption or cross-tier priority arbitration.
- FIFO ordering is preserved within each queue. Urgency is recorded but does not reorder work in this proof of concept.
- The workload is generated in-process. There is no production HTTP server or external network request listener.
- HTTP 429 is a simulated overload classification only; no HTTP response is sent.
- The job handlers are synthetic and do not perform real cryptographic authentication or signature verification.
- The 64-byte cache-line assumption and processor-affinity mapping are specific to the target-machine evaluation configuration.
- Linux-compatible paths are included for general portability testing; Windows x64 remains the authoritative target, particularly for QPC timing and processor-affinity validation.
- The AVX2 transfer experiment preserves data correctly, but the recorded comparison did not show a speed advantage over the reference copy.
- `Visualizer.py` performs offline analysis only; it is not a live dashboard and does not affect request processing.
- Successful-service latency percentiles exclude failed requests; failures remain included in request accounting and per-request terminal records.
- The completion timeline is a visualization of time-windowed completions, not a replacement for the aggregate completed-throughput calculation.

## Future Development

Potential post-POC work may include further evaluation of cache-line ownership strategies, alternative queue and scheduling policies, improved memory management, additional workload types and investigation of whether the independently useful queue or execution components can be adapted for other applications. Such work is outside the current proof-of-concept acceptance scope unless explicitly added through a later design revision.

## Disclaimer

This project is designed strictly for learning purposes and must not be considered a competitor to a professional application or production-grade task-processing system. It is an academic proof of concept intended to explore operating-system concepts and performance-oriented C++ engineering. It is not intended for deployment in production environments or for handling real security-critical workloads.

## Contact

For questions, feedback, feature requests or technical discussions, please use the repository's **Discussions** section.

For urgent matters, contact the repository owner at:\
[**muhammad.moazzam2775@gmail.com**](mailto:muhammad.moazzam2775@gmail.com)
