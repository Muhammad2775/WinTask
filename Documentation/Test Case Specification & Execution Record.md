# WinTask: Test Case Specification & Execution Record

**Project:** WinTask: High-Performance Priority-Based Task Scheduler & Processor for Windows  
**Document version:** 1.0: Final 40-case Windows proof-of-concept validation record  
**Status:** Executed all 40 cases passed on the authoritative Windows x64 target  
**Academic context:** Semester 5: Operating Systems (Lab Project)  
**Language baseline:** C++26  
**Primary platform:** Windows x64  
**Primary toolchain:** Clang 23.1.5, `clang-cl`, `x86_64-pc-windows-msvc`, Microsoft STL, Microsoft Build Tools for Visual Studio 2026  
**Companion document:** `README.md`

---

## 1. Purpose and scope

This document records the 40 validation and benchmark cases implemented by `WinTaskValidator.hpp` and the observed results from the final Windows evaluation. It replaces the earlier pending execution record. The suite is a proof-of-concept verification baseline for request representation, bounded SPSC queues, priority routing, worker lifecycle, synthetic handlers, accounting, diagnostics, CSV generation, offline visualization, and performance measurement.

The suite contains exactly 40 cases, TC-001 through TC-040. Some cases contain parameterized sub-runs or related assertions where these verify one system property. Such sub-runs do not increase the test-case count.

WinTask is an application-level request/task processor. It does not implement a production HTTP server, external network ingress, a Windows kernel scheduler, arbitrary process management, actual HTTP responses, cryptographic authentication, or a real digital-signature algorithm. HTTP 429 is used only as a simulated capacity-rejection classification.

### Platform scope

Windows x64 is the authoritative target. Non-Windows compatibility code, including Linux-oriented paths, is retained as a general architecture-portability exercise. It is not the project's primary runtime target and does not provide complete parity with Windows-specific behavior. TC-033 specifically validates the configured Windows processor-affinity assignments and is BLOCKED on a non-Windows host by design; it passed on the recorded Windows target.

## 2. Final execution environment

| Item | Recorded value |
|---|---|
| Operating system | Windows x64 |
| Windows build | `10.0.22621` |
| Compiler | Clang 23.1.5 |
| Compiler frontend | `clang-cl` (MSVC-compatible frontend) |
| Compiler target | `x86_64-pc-windows-msvc` |
| Standard library | Microsoft STL 145 |
| Build tools | Microsoft Build Tools for Visual Studio 2026 |
| Language mode | C++26; no fallback standard mode |
| Build configuration | Release for the full evaluation |
| AVX2 compiled | Yes |
| AVX2 supported by CPU/OS | Yes |
| Selected transfer path | AVX2 |
| 64-bit atomic runtime lock-free check | Yes |
| QPC frequency | 10,000,000 Hz (10 MHz) |
| Processor count reported | 12 |
| Processor affinity | Ingestor=0, High=2, Medium=4, Low=6 |
| Python visualization | Python 3 with Matplotlib; TC-035 passed |
| Exact CPU model / RAM configuration | Not retained in the console record reproduced here; see the generated `BenchmarkSummary.csv` environment columns |

CMake requires version 4.3.1 or newer. The Windows CMake configuration accepts Clang 23.1.5 or newer with the MSVC-compatible frontend and Microsoft STL. C++26 is mandatory.

## 3. Test strategy and execution rules

### 3.1 Test groups

| Group | Coverage | Test IDs | Count |
|---|---|---:|---:|
| A | Structure and configuration | TC-001–TC-004 | 4 |
| B | Request ingestion and data integrity | TC-005–TC-008 | 4 |
| C | SPSC queue correctness | TC-009–TC-016 | 8 |
| D | Concurrency and lifecycle | TC-017–TC-020 | 4 |
| E | Load shedding and accounting | TC-021–TC-024 | 4 |
| F | Job handlers and request semantics | TC-025–TC-032 | 8 |
| G | Windows platform, diagnostics and visualization | TC-033–TC-035 | 3 |
| H | Performance and scalability | TC-036–TC-040 | 5 |
| **Total** | | **TC-001–TC-040** | **40** |

### 3.2 Execution rules

- The engine's ingestor and three consumer threads are started and warmed with 36 deterministic, untimed requests before validator cases run.
- Standalone SPSC stress cases warm their dedicated test threads before their data-integrity sequences.
- Queue-full behavior is tested with controlled queue conditions rather than relying on timing luck.
- Concurrency cases use identifiable request IDs and payload patterns to detect loss, duplication, reordering, or corruption.
- Performance cases use the defined workload generator and calculate throughput from successful terminal completions over the complete measurement duration.
- CSV export occurs after accepted work has drained and worker threads have terminated.
- The Python visualizer runs outside the measured C++ request-processing interval.
- AVX2 and reference transfer paths are compared for data equivalence; a speed improvement is not an expected correctness condition.
- A stretch-target threshold is informational for TC-038. The test is a measurement, not a requirement that the hardware achieve a particular rate.

### 3.3 Status vocabulary

| Status | Meaning |
|---|---|
| PASS | All expected results for the case were observed. |
| FAIL | One or more expected results were not observed. |
| BLOCKED | A required platform or external prerequisite was unavailable. |
| INVALID | The run occurred, but execution conditions make the result unusable. |
| NOT RUN | No execution has been recorded. |

### 3.4 Final validation summary
<summary>Windows target result — 40 passed, 0 failed, 0 blocked</summary>

| Result | Count |
|---|---:|
| Passed | **40** |
| Failed | **0** |
| Blocked | **0** |
| Total | **40 / 40** |
| Overall result | **ALL PASSED** |

The validator printed a successful 36-request worker warm-up before TC-001 and reported every test from TC-001 through TC-040 as PASS.

---

## 4. Group A: Structure and configuration

| ID | Test case | Procedure and coverage | Expected result | Observed result | Status |
|---|---|---|---|---|---|
| TC-001 | Request structure validation | Verify descriptor, payload and slot sizes; documented member offsets; and trivial copyability. | 16-byte descriptor + 16-byte payload = 32-byte trivially-copyable slot; offsets match. | Sizes, offsets and trivial-copyability checks passed. | PASS |
| TC-002 | Queue configuration and storage footprint | Verify configured capacity for each queue, power-of-two capacity, total slot count and actual reserved storage. | High, Medium and Low each contain 524,288 slots; 1,572,864 total slots; 48 MiB total queue storage. | High=524,288, Medium=524,288, Low=524,288; 48 MiB reserved and partitioned upfront. | PASS |
| TC-003 | Queue and cache-line alignment | Verify 64-byte queue backing/object alignment, 32-byte slot stride and independent head/tail control-line placement. | Required alignments and slot stride are maintained. | Queue backing storage and `JobQueue` object were 64-byte aligned; slot stride remained 32 bytes; head/tail occupied separate 64-byte control lines. | PASS |
| TC-004 | Atomic and SIMD capability checks | Inspect runtime 64-bit atomic lock-free status, AVX2 compile-time availability, CPU/OS support and selected transfer path. | AVX2 is selected only when compiled and supported; runtime capability results are reported accurately. | 64-bit atomics were lock-free; AVX2 was compiled and supported; AVX2 path selected. | PASS |

## 5. Group B: Request ingestion and data integrity

| ID | Test case | Procedure and coverage | Expected result | Observed result | Status |
|---|---|---|---|---|---|
| TC-005 | Severity routing validation | Submit representative severities 1, 2, 3, 4 and 5. | Severities 1–2 route to Low, 3–4 to Medium, and 5 to High; each request is routed once. | All severity-to-priority mappings passed. | PASS |
| TC-006 | Invalid severity rejection | Submit invalid severity and job-type values through the controlled ingress path. | Invalid requests are rejected before queue publication and counted separately from capacity rejection. | Invalid severity/type values were rejected before publication and accounted separately. | PASS |
| TC-007 | Job-type classification and dispatch | Submit each declared job type. | Each supported type reaches its corresponding handler and a terminal outcome. | All three declared job types were accepted and dispatched. | PASS |
| TC-008 | Request-field preservation | Verify descriptor and payload contents across queue publication and consumption. | All 32 bytes are preserved without mutation or mixing. | All descriptor and payload bytes survived publication and consumption unchanged. | PASS |

## 6. Group C: SPSC queue correctness

| ID | Test case | Procedure and coverage | Expected result | Observed result | Status |
|---|---|---|---|---|---|
| TC-009 | Empty queue dequeue | Attempt to dequeue from an empty queue. | No item is returned and occupancy remains unchanged. | Empty dequeue reported no item and did not change occupancy. | PASS |
| TC-010 | FIFO ordering | Enqueue and dequeue a known sequence of eight requests. | Each request is consumed exactly once in insertion order. | Eight requests were consumed in original insertion order. | PASS |
| TC-011 | Full queue rejection | Fill a controlled eight-slot test queue and attempt a ninth enqueue. | The ninth item is rejected; no occupied slot is overwritten. | The ninth item was rejected and all eight occupied slots remained intact. | PASS |
| TC-012 | Ring wraparound and slot reuse | Drive repeated wraparound across the physical ring and reuse released slots. | Masked indexing wraps correctly without loss, corruption or reordering. | Five complete physical-ring wraparounds reused slots successfully. | PASS |
| TC-013 | Occupancy and counter invariants | Exercise empty, partial, full, wraparound and controlled `uint64_t` counter-rollover states. | Occupancy remains in `[0, capacity]` and counter differences remain valid. | Empty/partial/full transitions and counter rollover remained within occupancy bounds. | PASS |
| TC-014 | Producer publication visibility | Warm the dedicated producer/consumer test threads, then process correlated records. | Consumer never observes partially initialized or mixed records. | After 2,048 warm-up records, 100,000 correlated records passed without partial or mixed publication. | PASS |
| TC-015 | Consumer reclamation safety | Hold a consumer on a selected slot while the producer approaches the corresponding ring position. | Producer cannot reuse the slot before consumer release is published. | Slot was not reusable until `Release` published reclamation. | PASS |
| TC-016 | Sustained SPSC sequence-integrity stress | Warm dedicated test threads, then process a high-volume unique-ID sequence with verifiable payloads. | No accepted ID is lost, duplicated, reordered or corrupted. | After 4,096 warm-up jobs, 500,000 uniquely identified jobs completed without loss, duplication, reordering or corruption. | PASS |

## 7. Group D: Concurrency and lifecycle

| ID | Test case | Procedure and coverage | Expected result | Observed result | Status |
|---|---|---|---|---|---|
| TC-017 | Three-queue simultaneous execution | Generate mixed-priority traffic while all three consumers operate concurrently. | Each consumer processes only its assigned queue; all queues progress when work is available. | All three warmed consumers processed their own queues concurrently with reconciled counts. | PASS |
| TC-018 | Priority-tier isolation and independent progress | Apply high-priority-only traffic and inspect the other queue counters. | Queue ownership and capacities remain independent; no cross-tier borrowing occurs. | High-only traffic completed in High; Medium and Low received no borrowed work. | PASS |
| TC-019 | Job-state transition validation | Observe successful and failed jobs through Ready, Running and terminal states. | Valid jobs reach Completed or Failed; reserved Yielded and Cancelled states are not used by the POC path. | Requests reached Completed or Failed; Yielded/Cancelled remained unused. | PASS |
| TC-020 | Graceful shutdown and drain | Stop ingress while work remains pending, drain accepted work and join all worker threads. | No accepted request is abandoned; all four worker threads terminate cleanly. | 20,000 requests drained; explicit shutdown returned after all four worker threads joined. | PASS |

## 8. Group E: Load shedding and accounting

| ID | Test case | Procedure and coverage | Expected result | Observed result | Status |
|---|---|---|---|---|---|
| TC-021 | Per-tier saturation and isolation | Fill each tier's controlled queue to capacity, then attempt an additional enqueue. | Each queue rejects independently at capacity; unused space in another tier is not borrowed. | Each simulated tier filled to its own capacity and rejected the next item independently. | PASS |
| TC-022 | Load-shedding classification | Submit valid requests to a full destination queue and inspect rejection diagnostics. | Capacity rejection is recorded exactly once; HTTP 429 is only a simulated label. | Simulated capacity rejection was classified; no actual HTTP response or network listener was used. | PASS |
| TC-023 | Request-accounting reconciliation | Exercise valid, invalid, accepted, completed, failed and rejected accounting paths. | After drain, valid offered = accepted + capacity rejected; accepted = completed + failed; invalid is separate. | Offered=30, valid=20, invalid=10, accepted=20, completed=5, failed=15, rejected=0; identities reconciled. | PASS |
| TC-024 | Queue recovery after saturation | Saturate a queue, release slots by consuming requests, then submit more work. | Released slots become reusable without queue reinitialization. | Two released slots became reusable without reinitializing the queue. | PASS |

## 9. Group F: Job handlers and request semantics

| ID | Test case | Procedure and coverage | Expected result | Observed result | Status |
|---|---|---|---|---|---|
| TC-025 | Synthetic session-validation handler | Submit a known synthetic session token and a one-bit-corrupted token. | Declared deterministic validation accepts the expected token and rejects the corrupted token; no cryptographic-authentication claim is made. | Known synthetic token accepted and corrupted token rejected. | PASS |
| TC-026 | Synthetic telemetry-processing handler | Submit representative telemetry jobs and verify deterministic in-memory processing. | Bounded processing is deterministic and performs no synchronous file I/O in the consumer hot path. | Deterministic bounded in-memory telemetry transformation passed with no synchronous file I/O. | PASS |
| TC-027 | Synthetic compute/sign transformation | Repeat identical 64-bit inputs through the bit-mixing/rotation handler. | Identical inputs produce identical output; the transformation is not a signature algorithm. | Transformation was deterministic for identical input. | PASS |
| TC-028 | Urgency-field preservation | Submit requests using urgency values 0, 128 and 255. | Urgency values are preserved and reported without changing FIFO order. | Values 0/128/255 survived processing and did not change FIFO semantics. | PASS |
| TC-029 | Terminal state and status consistency | Exercise successful and controlled failed handler outcomes. | Terminal diagnostic state agrees with the request outcome. | Completed and Failed terminal records matched handler outcomes. | PASS |
| TC-030 | Unsupported job-type handling | Submit a controlled unsupported job-type value. | Request is counted invalid before queue publication or undefined handler dispatch. | Unsupported type was counted invalid; accepted count remained zero for the case. | PASS |
| TC-031 | Handler-failure containment | Force a controlled handler failure between successful requests. | Failure is recorded once; the consumer remains operational and processes subsequent work. | One controlled failure was recorded and the same consumer completed subsequent jobs. | PASS |
| TC-032 | Mixed job types across all priorities | Submit all three supported job types across High, Medium and Low queues. | Requests reach the correct handler and consumer; request/type/priority associations remain intact. | All job types reached the assigned handler across all priorities, with one terminal record per request. | PASS |

## 10. Group G: Windows platform, diagnostics and visualization

| ID | Test case | Procedure and coverage | Expected result | Observed result | Status |
|---|---|---|---|---|---|
| TC-033 | Thread-affinity validation | Start the ingestor and consumers and verify the configured Windows processor affinity. | Ingestor=0, High=2, Medium=4, Low=6; every assignment succeeds on the target machine. | All four threads were pinned to the configured logical processors. | PASS |
| TC-034 | QPC timing and fractional microsecond conversion | Verify cached QPC frequency, fractional tick conversion, ingress/terminal timestamps and run-duration boundary. | Conversion is correct; measured latency is ingress-to-terminal and included in run timing. | Cached QPC conversion passed; terminal records and run-duration boundary included ingress-to-terminal latency. | PASS |
| TC-035 | Dual-CSV and offline visualization validation | Validate both CSV schemas, matching RunIDs, numeric values, terminal-row counts, accounting, source-file preservation, nearest-rank percentiles, empty successful-sample behavior, malformed-input rejection and all chart outputs. | Valid fixtures pass; percentile fixture returns P50=50, P90=90, P95=95 and P99=99 µs; empty-sample groups are unavailable rather than zero; all four charts are created. | Both fixtures passed. The 300-row percentile fixture returned 50/90/95/99 µs for Overall and each queue. The empty-sample fixture reported Medium unavailable. Malformed input was rejected; source CSVs remained unchanged; all four charts were generated. | PASS |

### TC-035 chart outputs

- `QueueLatencyPercentiles.png`
- `LatencyDistribution.png`
- `CompletionTimeline.png`
- `QueueUtilizationAndAccounting.png`

The visualizer also generated `Visualizations/LatencyPercentiles.csv`. Visualization is performed after the C++ run and is not part of the measured request-processing interval.

## 11. Group H: Performance and scalability

The measurements below are observations from the executed validation/full-evaluation run. They are workload- and machine-specific. TC-038 treats the 1,000,000 requests/s objective as a stretch target; not reaching that threshold would not, by itself, constitute a correctness failure.

| ID | Benchmark | Workload / procedure | Observed result | Status |
|---|---|---|---|---|
| TC-036 | Baseline mixed-traffic benchmark | Generate 50,000 mixed-priority requests below queue saturation and measure completed throughput. | In the validation-gated full evaluation, 50,000 offered/accepted/completed; approximately 24,864,488.54 completed requests/s. | PASS |
| TC-037 | One-million-request workload volume | Process 1,000,000 uniquely generated requests and reconcile all accounting after drain. | 1,000,000 offered, valid, accepted and completed; zero failed, invalid or capacity-rejected. This is total request volume, not a per-second claim. | PASS |
| TC-038 | One-million requests/second target measurement | Measure completed requests over a defined 250,000-request workload interval. | Approximately 23,585,795.69 completed requests/s; the 1,000,000 requests/s stretch target was reached. | PASS |
| TC-039 | Priority-distribution sensitivity | Compare balanced traffic with an intentionally skewed 80/10/10 High/Medium/Low distribution. | Both profiles reconciled. Skewed routed counts were High=48,000, Medium=6,000, Low=6,000. | PASS |
| TC-040 | AVX2 versus reference slot transfer | Compare 4,096 32-byte slots over 100 repetitions using identical source data. | Reference=270.8 µs; AVX2=278.5 µs; output records identical. The AVX2 fixture was slightly slower; no speedup is claimed. | PASS |

## 12. Full-evaluation run record

The validation-gated full evaluation ran after the validator reported 40/40 passing cases.

### 12.1 Run-level accounting and timing

| Metric | Result |
|---|---:|
| Run ID | `WT-1797094585855858300-3` |
| Run status | Complete |
| Requests offered | 1,000,000 |
| Valid requests | 1,000,000 |
| Accepted | 1,000,000 |
| Completed | 1,000,000 |
| Failed | 0 |
| Invalid | 0 |
| Capacity rejected | 0 |
| Ingestion duration | 43,930.80 µs |
| Drain duration | 0.40 µs |
| Total / measurement duration | 43,931.20 µs |
| Completed throughput | **22,762,865.57 requests/s** |
| QPC frequency | 10,000,000 Hz |
| Stretch target | Reached |

Accounting reconciled: all 1,000,000 valid requests were accepted and completed, with no failures or capacity rejections. Ingestion plus drain matched the reported measurement duration.

### 12.2 Per-queue occupancy

| Queue | Capacity | Peak occupancy | Peak utilization |
|---|---:|---:|---:|
| High | 524,288 | 31 | ~0.0059% |
| Medium | 524,288 | 82 | ~0.0156% |
| Low | 524,288 | 516 | ~0.0984% |

Peak occupancy is a per-queue maximum. The Overall summary leaves peak occupancy blank rather than adding maxima that may have occurred at different times.

### 12.3 Successful-service latency statistics

Nearest-rank percentiles are calculated from Completed rows only.

| Scope | Samples | Mean | P50 | P90 | P95 | P99 | Maximum |
|---|---:|---:|---:|---:|---:|---:|---:|
| Overall | 1,000,000 | 0.527 µs | 0.3 µs | 0.6 µs | 1.8 µs | 4.3 µs | 93.0 µs |
| High | As recorded in percentile output | 0.223 µs | 0.2 µs | 0.3 µs | 0.3 µs | 1.3 µs | 83.2 µs |
| Medium | As recorded in percentile output | 0.452 µs | 0.3 µs | 0.7 µs | 1.6 µs | 3.6 µs | 93.0 µs |
| Low | As recorded in percentile output | 0.753 µs | 0.3 µs | 1.0 µs | 3.1 µs | 8.8 µs | 86.9 µs |

The 10 MHz QPC frequency corresponds to 0.1 µs per counter tick. A reported 0.0 µs minimum can therefore represent two timestamp samples landing on the same counter tick; it must not be interpreted as proof that actual processing took zero time.

## 13. CSV contract and offline output validation

### 13.1 `BenchmarkResults.csv`

Required columns:

```text
RunID,JobID,PriorityClass,Severity,JobType,Urgency,Status,IngressElapsedMicroseconds,CompletionElapsedMicroseconds,LatencyMicroseconds
```

This file contains one terminal record for each accepted request reaching Completed or Failed. Invalid and capacity-rejected requests are represented in summary accounting rather than as consumer terminal rows.

### 13.2 `BenchmarkSummary.csv`

Four rows per run, with `QueueScope` values Overall, High, Medium and Low. Required columns:

```text
RunID,RunStatus,QueueScope,QueueCapacity,RequestsOffered,ValidRequestsOffered,InvalidRequests,Accepted,Completed,Failed,CapacityRejected,PeakOccupancy,IngestionDurationMicroseconds,DrainDurationMicroseconds,TotalRunDurationMicroseconds,MeasurementDurationMicroseconds,CompletedThroughputRPS,QPCFrequencyHz,WorkloadProfile,SeverityDistribution,JobTypeDistribution,BuildConfiguration,AVX2Mode,CPUModel,PhysicalCoreCount,LogicalProcessorCount,WindowsBuild,CompilerVersion,CompilerTarget,StandardLibrary,AffinityMapping
```

The Overall row holds global accounting and completed throughput. `PeakOccupancy` is blank for Overall; it is recorded independently for each queue. Queue-row offered counts describe requests routed to that priority tier.

### 13.3 `Visualizations/LatencyPercentiles.csv`

Required columns:

```text
RunID,QueueScope,SampleCount,MinLatencyMicroseconds,MeanLatencyMicroseconds,P50Microseconds,P90Microseconds,P95Microseconds,P99Microseconds,MaxLatencyMicroseconds
```

The file contains Overall, High, Medium and Low scopes. Percentiles use the nearest-rank definition: after sorting N successful latency samples, percentile p selects the one-based rank `ceil(p × N)`. Empty successful-sample groups use zero samples with blank/unavailable statistics.

### 13.4 Chart outputs

- `QueueLatencyPercentiles.png`: P50/P90/P95/P99 comparison across priority tiers.
- `LatencyDistribution.png`: Successful-service latency distribution and outlier view.
- `CompletionTimeline.png`: Completed requests over elapsed-time bins (1,000 µs default).
- `QueueUtilizationAndAccounting.png`: Peak occupancy and request accounting. Occupancy is plotted as actual slot counts so low utilization remains visible; utilization can be shown as labels.

The input CSV files are not modified by the visualizer. Charting and CSV formatting are offline operations, not part of the C++ hot path.

## 14. Portability and platform-specific deviations

The project includes non-Windows compatibility paths so the overall architecture can be compiled and exercised in a non-Windows development environment. The CMake configuration labels this a portable development build, not the authoritative target build. The Windows-specific affinity case TC-033 deliberately returns BLOCKED outside Windows. A Linux build is useful for checking general portability, but it does not establish Windows affinity, Windows QPC behavior, or full feature equivalence.

The final recorded test campaign in this document was run on Windows x64. All 40 cases passed there; no cases were blocked in that target run.

## 15. Defect and deviation log

| ID | Test case | Observation / deviation | Resolution or interpretation | Status |
|---|---|---|---|---|
| DEV-001 | TC-040 | The AVX2 32-byte slot-copy fixture was slightly slower than the reference copy in the recorded full evaluation (278.5 µs vs 270.8 µs). | Preserve the experiment and correctness result, but make no AVX2 performance-improvement claim. | Recorded |
| DEV-002 | TC-033 | Affinity validation is Windows-specific and cannot be fully verified on Linux. | Non-Windows execution reports BLOCKED for this case; final Windows target run passed it. | Resolved for Windows sign-off |
| DEV-003 | — | Earlier documentation described obsolete queue capacities/storage and an older language baseline. | This document updates those values to the implemented equal-capacity queues, 48 MiB allocation and mandatory C++26 baseline. | Updated |

No outstanding failed test case is recorded for the final Windows target run.

## 16. Final test sign-off

| Acceptance item | Final Windows target status |
|---|---|
| Request structure, field offsets and trivial-copyability | PASS |
| Queue capacity, storage footprint and alignment | PASS |
| Severity routing and invalid-input rejection | PASS |
| SPSC FIFO, wraparound, occupancy, publication and reclamation | PASS |
| Sustained queue sequence integrity | PASS |
| Concurrent three-queue processing and tier isolation | PASS |
| Job state, graceful drain and worker shutdown | PASS |
| Load shedding and accounting reconciliation | PASS |
| All three synthetic handlers and failure containment | PASS |
| Urgency preservation and FIFO semantics | PASS |
| Windows processor affinity and QPC timing | PASS |
| Dual-CSV validation and offline visualizer fixtures | PASS |
| 1,000,000-request workload volume | PASS |
| Completed-throughput measurement and stretch-target reporting | PASS |
| Priority-distribution sensitivity | PASS |
| AVX2/reference data equivalence | PASS |

**Final result:** 40 PASS / 0 FAIL / 0 BLOCKED  
**Target:** Windows x64  
**Run ID:** `WT-1797094585855858300-3`  
**Final evaluation status:** Complete

---

*This test record documents an academic proof of concept and its observed test environment. Results should be reproduced on the intended machine before being generalized to other hardware or treated as production performance guarantees.*