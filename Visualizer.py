"""
Visualizer.py
Offline validation and visualization for WinTask benchmark output.

Inputs are the C++-generated BenchmarkResults.csv and BenchmarkSummary.csv.
This script never modifies either input. It validates run identity, schemas,
numeric values, terminal-record counts, queue accounting, and timing before it
creates derived latency statistics and charts.

Latency statistics use successful (Status=Completed) requests only. P50/P90/
P95/P99 use the nearest-rank definition: sorted sample at one-based rank
ceil(p * N). Empty sample groups are exported as blank/unavailable, not zero.

Run this script manually after WinTask.exe has completed and exported both CSVs.
Python 3 and Matplotlib are required. This tool is not part of the C++ hot path.
"""

from __future__ import annotations

import argparse
import csv
import math
import statistics
import sys
from collections import Counter
from pathlib import Path
from typing import Any

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

RESULT_COLUMNS = (
    "RunID", "JobID", "PriorityClass", "Severity", "JobType", "Urgency",
    "Status", "IngressElapsedMicroseconds", "CompletionElapsedMicroseconds",
    "LatencyMicroseconds",
)
SUMMARY_COLUMNS = (
    "RunID", "RunStatus", "QueueScope", "QueueCapacity", "RequestsOffered",
    "ValidRequestsOffered", "InvalidRequests", "Accepted", "Completed",
    "Failed", "CapacityRejected", "PeakOccupancy", "IngestionDurationMicroseconds",
    "DrainDurationMicroseconds", "TotalRunDurationMicroseconds",
    "MeasurementDurationMicroseconds", "CompletedThroughputRPS", "QPCFrequencyHz",
    "WorkloadProfile", "SeverityDistribution", "JobTypeDistribution",
    "BuildConfiguration", "AVX2Mode", "CPUModel", "PhysicalCoreCount",
    "LogicalProcessorCount", "WindowsBuild", "CompilerVersion", "CompilerTarget",
    "StandardLibrary", "AffinityMapping",
)
PERCENTILE_COLUMNS = (
    "RunID", "QueueScope", "SampleCount", "MinLatencyMicroseconds",
    "MeanLatencyMicroseconds", "P50Microseconds", "P90Microseconds",
    "P95Microseconds", "P99Microseconds", "MaxLatencyMicroseconds",
)
SCOPES = ("Overall", "High", "Medium", "Low")
QUEUES = ("High", "Medium", "Low")
JOB_TYPES = {"VALIDATE_SESSION", "TELEMETRY_LOG", "COMPUTE_SIGN"}
TERMINAL_STATUSES = {"Completed", "Failed"}

class ValidationError(RuntimeError):
    """Raised when the source CSVs cannot represent a valid completed run."""

def _read_csv(path: Path, required_columns: tuple[str, ...]) -> list[dict[str, str]]:
    if not path.is_file():
        raise ValidationError(f"Input file does not exist: {path}")
    with path.open("r", encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream)
        if reader.fieldnames is None:
            raise ValidationError(f"CSV has no header: {path}")
        if len(reader.fieldnames) != len(set(reader.fieldnames)):
            raise ValidationError(f"{path.name} contains duplicate column names")
        missing = [column for column in required_columns if column not in reader.fieldnames]
        if missing:
            raise ValidationError(f"{path.name} is missing required columns: {', '.join(missing)}")
        rows = list(reader)
    for index, row in enumerate(rows, start=2):
        if row.get(None):
            raise ValidationError(f"{path.name} row {index} contains unexpected extra fields")
        absent = [column for column in required_columns if row.get(column) is None]
        if absent:
            raise ValidationError(
                f"{path.name} row {index} is missing values for columns: {', '.join(absent)}"
            )
    return rows

def _integer(row: dict[str, str], field: str, context: str, *, blank_ok: bool = False) -> int | None:
    raw = row.get(field, "")
    if raw is None or raw.strip() == "":
        if blank_ok:
            return None
        raise ValidationError(f"{context}: {field} is blank")
    try:
        value = int(raw)
    except (TypeError, ValueError) as exc:
        raise ValidationError(f"{context}: {field} is not an integer: {raw!r}") from exc
    return value

def _number(row: dict[str, str], field: str, context: str, *, blank_ok: bool = False) -> float | None:
    raw = row.get(field, "")
    if raw is None or raw.strip() == "":
        if blank_ok:
            return None
        raise ValidationError(f"{context}: {field} is blank")
    try:
        value = float(raw)
    except (TypeError, ValueError) as exc:
        raise ValidationError(f"{context}: {field} is not numeric: {raw!r}") from exc
    if not math.isfinite(value):
        raise ValidationError(f"{context}: {field} must be finite")
    return value

def _nearest_rank(samples: list[float], percentile: float) -> float:
    ordered = sorted(samples)
    rank = max(1, math.ceil(percentile * len(ordered)))
    return ordered[rank - 1]

def _latency_statistics(samples: list[float]) -> dict[str, Any]:
    if not samples:
        return {
            "SampleCount": 0,
            "MinLatencyMicroseconds": "",
            "MeanLatencyMicroseconds": "",
            "P50Microseconds": "",
            "P90Microseconds": "",
            "P95Microseconds": "",
            "P99Microseconds": "",
            "MaxLatencyMicroseconds": "",
        }
    return {
        "SampleCount": len(samples),
        "MinLatencyMicroseconds": min(samples),
        "MeanLatencyMicroseconds": statistics.fmean(samples),
        "P50Microseconds": _nearest_rank(samples, 0.50),
        "P90Microseconds": _nearest_rank(samples, 0.90),
        "P95Microseconds": _nearest_rank(samples, 0.95),
        "P99Microseconds": _nearest_rank(samples, 0.99),
        "MaxLatencyMicroseconds": max(samples),
    }

def validate_inputs(results: list[dict[str, str]],
                    summaries: list[dict[str, str]]) -> tuple[str, dict[str, dict[str, Any]]]:
    if len(summaries) != 4:
        raise ValidationError(f"BenchmarkSummary.csv must contain exactly four scope rows; found {len(summaries)}")

    summary_by_scope: dict[str, dict[str, Any]] = {}
    run_ids = {row["RunID"].strip() for row in summaries}
    if len(run_ids) != 1 or not next(iter(run_ids), ""):
        raise ValidationError("BenchmarkSummary.csv rows must share one non-empty RunID")
    run_id = next(iter(run_ids))

    for index, row in enumerate(summaries, start=1):
        context = f"summary row {index}"
        scope = row["QueueScope"].strip()
        if scope not in SCOPES:
            raise ValidationError(f"{context}: unsupported QueueScope {scope!r}")
        if scope in summary_by_scope:
            raise ValidationError(f"Duplicate QueueScope row: {scope}")
        if row["RunStatus"].strip() != "Complete":
            raise ValidationError(
                f"RunStatus is {row['RunStatus']!r}; incomplete or invalid runs are not plotted as completed benchmarks"
            )
        summary_by_scope[scope] = row

    if set(summary_by_scope) != set(SCOPES):
        raise ValidationError("Summary must contain Overall, High, Medium and Low rows")

    if results:
        result_run_ids = {row["RunID"].strip() for row in results}
        if result_run_ids != {run_id}:
            raise ValidationError("BenchmarkResults.csv and BenchmarkSummary.csv RunIDs do not match")
    elif _integer(summary_by_scope["Overall"], "Accepted", "Overall summary") != 0:
        raise ValidationError("No per-request rows exist although the Overall summary reports accepted work")

    parsed: dict[str, dict[str, Any]] = {}
    integer_fields = (
        "QueueCapacity", "RequestsOffered", "ValidRequestsOffered", "InvalidRequests",
        "Accepted", "Completed", "Failed", "CapacityRejected",
        "PhysicalCoreCount", "LogicalProcessorCount",
    )
    float_fields = (
        "IngestionDurationMicroseconds", "DrainDurationMicroseconds",
        "TotalRunDurationMicroseconds", "MeasurementDurationMicroseconds", "QPCFrequencyHz",
    )
    for scope in SCOPES:
        row = summary_by_scope[scope]
        context = f"{scope} summary"
        item: dict[str, Any] = dict(row)
        for field in integer_fields:
            item[field] = _integer(row, field, context)
            if item[field] is not None and item[field] < 0:
                raise ValidationError(f"{context}: {field} cannot be negative")
        for field in float_fields:
            item[field] = _number(row, field, context)
            if item[field] is not None and item[field] < 0:
                raise ValidationError(f"{context}: {field} cannot be negative")
        item["PeakOccupancy"] = _integer(row, "PeakOccupancy", context, blank_ok=(scope == "Overall"))
        if scope == "Overall" and item["PeakOccupancy"] is not None:
            raise ValidationError("Overall PeakOccupancy must be blank; queue peaks are not additive")
        if scope != "Overall" and item["PeakOccupancy"] is None:
            raise ValidationError(f"{context}: PeakOccupancy must be populated for a queue row")
        if item["PeakOccupancy"] is not None and item["PeakOccupancy"] < 0:
            raise ValidationError(f"{context}: PeakOccupancy cannot be negative")
        item["CompletedThroughputRPS"] = _number(
            row, "CompletedThroughputRPS", context, blank_ok=(scope != "Overall" or
                item["MeasurementDurationMicroseconds"] == 0.0)
        )
        parsed[scope] = item

    overall = parsed["Overall"]
    if overall["QPCFrequencyHz"] <= 0:
        raise ValidationError("QPCFrequencyHz must be positive")
    if overall["RequestsOffered"] != overall["ValidRequestsOffered"] + overall["InvalidRequests"]:
        raise ValidationError("Overall accounting mismatch: RequestsOffered != ValidRequestsOffered + InvalidRequests")
    if overall["ValidRequestsOffered"] != overall["Accepted"] + overall["CapacityRejected"]:
        raise ValidationError("Overall accounting mismatch: ValidRequestsOffered != Accepted + CapacityRejected")
    if overall["Accepted"] != overall["Completed"] + overall["Failed"]:
        raise ValidationError("Overall accounting mismatch: Accepted != Completed + Failed")

    sum_fields = ("ValidRequestsOffered", "Accepted", "Completed", "Failed", "CapacityRejected")
    for field in sum_fields:
        tier_sum = sum(parsed[queue][field] for queue in QUEUES)
        if tier_sum != overall[field]:
            raise ValidationError(f"Overall {field} ({overall[field]}) does not equal the sum of queue rows ({tier_sum})")

    for queue in QUEUES:
        item = parsed[queue]
        if item["RequestsOffered"] != item["ValidRequestsOffered"]:
            raise ValidationError(f"{queue}: RequestsOffered must equal valid requests routed to that tier")
        if item["InvalidRequests"] != 0:
            raise ValidationError(f"{queue}: InvalidRequests must be zero; invalid requests have no valid tier")
        if item["ValidRequestsOffered"] != item["Accepted"] + item["CapacityRejected"]:
            raise ValidationError(f"{queue}: ValidRequestsOffered != Accepted + CapacityRejected")
        if item["Accepted"] != item["Completed"] + item["Failed"]:
            raise ValidationError(f"{queue}: Accepted != Completed + Failed")
        if item["QueueCapacity"] <= 0 or item["PeakOccupancy"] > item["QueueCapacity"]:
            raise ValidationError(f"{queue}: invalid capacity or PeakOccupancy exceeds QueueCapacity")
        if item["PeakOccupancy"] > item["Accepted"]:
            raise ValidationError(f"{queue}: PeakOccupancy cannot exceed cumulative Accepted requests")
        if item["CompletedThroughputRPS"] is not None:
            raise ValidationError(f"{queue}: CompletedThroughputRPS must be blank; throughput is reported only Overall")

    if overall["QueueCapacity"] != sum(parsed[q]["QueueCapacity"] for q in QUEUES):
        raise ValidationError("Overall QueueCapacity must equal the sum of High, Medium and Low capacities")
    if overall["QueueCapacity"] != 1_572_864 or any(
        parsed[queue]["QueueCapacity"] != 524_288 for queue in QUEUES
    ):
        raise ValidationError("Queue capacities do not match the current 524,288-slot-per-tier / 48 MiB baseline")

    if not math.isclose(
        overall["TotalRunDurationMicroseconds"],
        overall["IngestionDurationMicroseconds"] + overall["DrainDurationMicroseconds"],
        rel_tol=1e-5, abs_tol=0.002,
    ):
        raise ValidationError("Overall total-run duration does not reconcile with ingestion plus drain duration")
    if not math.isclose(
        overall["MeasurementDurationMicroseconds"],
        overall["TotalRunDurationMicroseconds"],
        rel_tol=1e-5, abs_tol=0.002,
    ):
        raise ValidationError("For a complete run, measurement duration must equal total-run duration")
    if overall["MeasurementDurationMicroseconds"] > 0.0:
        expected_rps = overall["Completed"] / (overall["MeasurementDurationMicroseconds"] / 1_000_000.0)
        actual_rps = overall["CompletedThroughputRPS"]
        if actual_rps is None or not math.isclose(actual_rps, expected_rps, rel_tol=1e-5, abs_tol=0.5):
            raise ValidationError("CompletedThroughputRPS does not equal successful completions divided by measurement duration")
    elif overall["CompletedThroughputRPS"] is not None:
        raise ValidationError("CompletedThroughputRPS must be blank for a zero measurement duration")

    # All run-level metadata is repeated across the four summary scopes. A
    # mismatch means the summary rows cannot be treated as one coherent run.
    repeated_metadata = (
        "QPCFrequencyHz", "WorkloadProfile", "SeverityDistribution", "JobTypeDistribution",
        "BuildConfiguration", "AVX2Mode", "CPUModel", "PhysicalCoreCount",
        "LogicalProcessorCount", "WindowsBuild", "CompilerVersion", "CompilerTarget",
        "StandardLibrary", "AffinityMapping",
    )
    for queue in QUEUES:
        for field in repeated_metadata:
            if summary_by_scope[queue][field] != summary_by_scope["Overall"][field]:
                raise ValidationError(f"{queue}: run metadata field {field} differs from Overall")
        for field in ("IngestionDurationMicroseconds", "DrainDurationMicroseconds",
                      "TotalRunDurationMicroseconds", "MeasurementDurationMicroseconds"):
            queue_value = parsed[queue][field]
            overall_value = overall[field]
            if not math.isclose(queue_value, overall_value, rel_tol=1e-5, abs_tol=0.002):
                raise ValidationError(f"{queue}: {field} differs from the Overall run duration")

    # Each accepted request must produce one and only one terminal record in a
    # complete run. Validate identity, routing, timing and status before plots.
    seen_ids: set[int] = set()
    record_counts: Counter[str] = Counter()
    completed_counts: Counter[str] = Counter()
    failed_counts: Counter[str] = Counter()
    for index, row in enumerate(results, start=1):
        context = f"result row {index}"
        if row["RunID"].strip() != run_id:
            raise ValidationError(f"{context}: RunID mismatch")
        job_id = _integer(row, "JobID", context)
        if job_id < 0 or job_id > 0xFFFFFFFF:
            raise ValidationError(f"{context}: JobID is outside the uint32 range")
        if job_id in seen_ids:
            raise ValidationError(f"{context}: duplicate JobID {job_id}")
        seen_ids.add(job_id)
        scope = row["PriorityClass"].strip()
        if scope not in QUEUES:
            raise ValidationError(f"{context}: unsupported PriorityClass {scope!r}")
        severity = _integer(row, "Severity", context)
        urgency = _integer(row, "Urgency", context)
        if urgency < 0 or urgency > 255:
            raise ValidationError(f"{context}: Urgency is outside the uint8 range")
        expected = "High" if severity == 5 else "Medium" if severity in (3, 4) else "Low" if severity in (1, 2) else None
        if expected != scope:
            raise ValidationError(f"{context}: severity {severity} does not route to {scope}")
        if row["JobType"].strip() not in JOB_TYPES:
            raise ValidationError(f"{context}: unsupported JobType {row['JobType']!r}")
        status = row["Status"].strip()
        if status not in TERMINAL_STATUSES:
            raise ValidationError(f"{context}: non-terminal Status {status!r}")
        ingress = _number(row, "IngressElapsedMicroseconds", context)
        completion = _number(row, "CompletionElapsedMicroseconds", context)
        latency = _number(row, "LatencyMicroseconds", context)
        if min(ingress, completion, latency) < 0 or completion < ingress:
            raise ValidationError(f"{context}: invalid ingress/completion/latency ordering")
        if completion > overall["MeasurementDurationMicroseconds"] + 0.002:
            raise ValidationError(f"{context}: terminal timestamp exceeds the complete run measurement interval")
        observed_latency = completion - ingress
        if not math.isclose(observed_latency, latency, rel_tol=1e-5, abs_tol=0.002):
            raise ValidationError(f"{context}: LatencyMicroseconds does not match completion minus ingress")
        record_counts[scope] += 1
        if status == "Completed":
            completed_counts[scope] += 1
        else:
            failed_counts[scope] += 1

    if len(results) != overall["Accepted"]:
        raise ValidationError(
            f"Complete run has {len(results)} terminal rows but Overall Accepted is {overall['Accepted']}"
        )
    if sum(record_counts.values()) != overall["Completed"] + overall["Failed"]:
        raise ValidationError("Per-request terminal rows do not reconcile with Overall Completed + Failed")
    for queue in QUEUES:
        if record_counts[queue] != parsed[queue]["Accepted"]:
            raise ValidationError(f"{queue}: terminal row count does not equal Accepted")
        if completed_counts[queue] != parsed[queue]["Completed"]:
            raise ValidationError(f"{queue}: successful per-request rows do not equal Completed")
        if failed_counts[queue] != parsed[queue]["Failed"]:
            raise ValidationError(f"{queue}: failed per-request rows do not equal Failed")
    return run_id, parsed

def write_percentiles(path: Path, run_id: str,
                      grouped_samples: dict[str, list[float]]) -> dict[str, dict[str, Any]]:
    output_rows: list[dict[str, Any]] = []
    stats_by_scope: dict[str, dict[str, Any]] = {}
    for scope in SCOPES:
        stats = _latency_statistics(grouped_samples[scope])
        stats_by_scope[scope] = stats
        output_rows.append({"RunID": run_id, "QueueScope": scope, **stats})

    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=PERCENTILE_COLUMNS)
        writer.writeheader()
        writer.writerows(output_rows)
    return stats_by_scope

def create_charts(results: list[dict[str, str]],
                  summaries: dict[str, dict[str, Any]],
                  grouped_samples: dict[str, list[float]],
                  stats: dict[str, dict[str, Any]],
                  output_dir: Path,
                  bin_width_us: float) -> None:
    output_dir.mkdir(parents=True, exist_ok=True)

    # 1. High/Medium/Low nearest-rank latency percentile comparison.
    fig, ax = plt.subplots(figsize=(10, 6))
    percentile_names = ("P50Microseconds", "P90Microseconds", "P95Microseconds", "P99Microseconds")
    labels = ("P50", "P90", "P95", "P99")
    x_positions = list(range(len(QUEUES)))
    bar_width = 0.18
    any_percentile = False
    for index, (field, label) in enumerate(zip(percentile_names, labels)):
        values = [stats[queue][field] if stats[queue][field] != "" else math.nan for queue in QUEUES]
        if any(math.isfinite(value) for value in values):
            any_percentile = True
        offsets = [x + (index - 1.5) * bar_width for x in x_positions]
        ax.bar(offsets, values, width=bar_width, label=label)
    ax.set_xticks(x_positions)
    ax.set_xticklabels(QUEUES)
    ax.set_ylabel("Latency (microseconds)")
    ax.set_title("Queue latency percentiles (successful requests)")
    if any_percentile:
        ax.legend()
    else:
        ax.text(0.5, 0.5, "No successful samples", ha="center", va="center", transform=ax.transAxes)
    ax.grid(axis="y", alpha=0.25)
    fig.tight_layout()
    fig.savefig(output_dir / "QueueLatencyPercentiles.png", dpi=160)
    plt.close(fig)

    # 2. Per-queue successful-service latency distribution.
    fig, ax = plt.subplots(figsize=(10, 6))
    data = [grouped_samples[queue] for queue in QUEUES if grouped_samples[queue]]
    present_labels = [queue for queue in QUEUES if grouped_samples[queue]]
    if data:
        # Matplotlib renamed the boxplot label keyword in newer releases.
        try:
            ax.boxplot(data, tick_labels=present_labels, showfliers=True)
        except TypeError:
            ax.boxplot(data, labels=present_labels, showfliers=True)
        ax.set_ylabel("Latency (microseconds)")
    else:
        ax.text(0.5, 0.5, "No successful samples", ha="center", va="center", transform=ax.transAxes)
    ax.set_title("Successful request latency distribution by queue")
    ax.grid(axis="y", alpha=0.25)
    fig.tight_layout()
    fig.savefig(output_dir / "LatencyDistribution.png", dpi=160)
    plt.close(fig)

    # 3. Time-binned successful completions. This is explanatory telemetry,
    # not the authoritative run-level completed-throughput calculation.
    fig, ax = plt.subplots(figsize=(11, 6))
    if results:
        completion_times = [
            float(row["CompletionElapsedMicroseconds"])
            for row in results if row["Status"].strip() == "Completed"
        ]
    else:
        completion_times = []
    if completion_times:
        bins = Counter(int(value // bin_width_us) for value in completion_times)
        x_values = sorted(bins)
        y_values = [bins[value] for value in x_values]
        ax.plot([value * bin_width_us for value in x_values], y_values, marker="o")
        ax.set_xlabel("Elapsed time from run start (microseconds)")
        ax.set_ylabel(f"Successful completions per {bin_width_us:g} µs window")
    else:
        ax.text(0.5, 0.5, "No successful completions", ha="center", va="center", transform=ax.transAxes)
    ax.set_title("Completion timeline (time-binned successful completions)")
    ax.grid(alpha=0.25)
    fig.tight_layout()
    fig.savefig(output_dir / "CompletionTimeline.png", dpi=160)
    plt.close(fig)

    # 4. Queue occupancy and accounting. Separate axes prevent request counts
    # and occupancy percentage from being interpreted on the same scale.
    fig, (occupancy_ax, accounting_ax) = plt.subplots(2, 1, figsize=(11, 9))
    capacities = [summaries[queue]["QueueCapacity"] for queue in QUEUES]
    peaks = [summaries[queue]["PeakOccupancy"] for queue in QUEUES]
    utilization = [(peak / capacity * 100.0) if capacity else 0.0
                   for peak, capacity in zip(peaks, capacities)]

    # Plot occupied-slot counts so low utilization remains visible. The former
    # fixed 0-100% axis hid the bars when peak occupancy was below 0.1%.
    occupancy_ax.bar(QUEUES, peaks)
    occupancy_upper = max(1.0, max(peaks, default=0) * 1.20)
    occupancy_ax.set_ylim(0, occupancy_upper)
    occupancy_ax.set_ylabel("Peak occupied slots")
    capacity_label = ", ".join(
        f"{queue}: {capacity:,}" for queue, capacity in zip(QUEUES, capacities)
    )
    occupancy_ax.set_title(f"Peak queue occupancy (capacity — {capacity_label})")
    for index, (peak, percentage) in enumerate(zip(peaks, utilization)):
        occupancy_ax.annotate(
            f"{peak:,} ({percentage:.3f}%)",
            (index, peak),
            xytext=(0, 4),
            textcoords="offset points",
            ha="center",
            va="bottom",
            fontsize=8,
        )
    occupancy_ax.grid(axis="y", alpha=0.25)

    x = list(range(len(QUEUES)))
    width = 0.16
    fields = (
        ("ValidRequestsOffered", "Routed valid"),
        ("Accepted", "Accepted"),
        ("Completed", "Completed"),
        ("Failed", "Failed"),
        ("CapacityRejected", "Capacity rejected"),
    )
    for index, (field, label) in enumerate(fields):
        values = [summaries[queue][field] for queue in QUEUES]
        accounting_ax.bar([position + (index - 2) * width for position in x],
                          values, width=width, label=label)
    accounting_ax.set_xticks(x)
    accounting_ax.set_xticklabels(QUEUES)
    accounting_ax.set_ylabel("Request count")
    accounting_ax.set_title("Per-queue request accounting")
    accounting_ax.legend(ncol=3)
    accounting_ax.grid(axis="y", alpha=0.25)
    fig.tight_layout()
    fig.savefig(output_dir / "QueueUtilizationAndAccounting.png", dpi=160)
    plt.close(fig)

def run(results_path: Path, summary_path: Path, output_dir: Path,
        bin_width_us: float) -> int:
    if not math.isfinite(bin_width_us) or bin_width_us <= 0:
        raise ValidationError("Completion timeline bin width must be a positive finite number")
    results = _read_csv(results_path, RESULT_COLUMNS)
    summaries = _read_csv(summary_path, SUMMARY_COLUMNS)
    run_id, parsed_summaries = validate_inputs(results, summaries)

    grouped_samples: dict[str, list[float]] = {scope: [] for scope in SCOPES}
    for row in results:
        if row["Status"].strip() != "Completed":
            continue
        latency = float(row["LatencyMicroseconds"])
        grouped_samples["Overall"].append(latency)
        grouped_samples[row["PriorityClass"].strip()].append(latency)

    output_dir.mkdir(parents=True, exist_ok=True)
    stats = write_percentiles(output_dir / "LatencyPercentiles.csv", run_id, grouped_samples)
    create_charts(results, parsed_summaries, grouped_samples, stats, output_dir, bin_width_us)

    print(f"Run {run_id}: validated successfully")
    print(f"Terminal rows: {len(results)} | Completed: {parsed_summaries['Overall']['Completed']} "
          f"| Failed: {parsed_summaries['Overall']['Failed']}")
    print("Nearest-rank latency percentiles (microseconds; Completed requests only):")
    for scope in SCOPES:
        entry = stats[scope]
        if entry["SampleCount"] == 0:
            print(f"  {scope:<7} samples=0; latency statistics unavailable")
        else:
            print(f"  {scope:<7} n={entry['SampleCount']}, "
                  f"P50={entry['P50Microseconds']:.6f}, "
                  f"P90={entry['P90Microseconds']:.6f}, "
                  f"P95={entry['P95Microseconds']:.6f}, "
                  f"P99={entry['P99Microseconds']:.6f}")
    print(f"Wrote percentile data and four charts to: {output_dir.resolve()}")
    return 0

def main() -> int:
    parser = argparse.ArgumentParser(description="Validate and visualize WinTask benchmark CSV files.")
    parser.add_argument("--results", type=Path, default=Path("BenchmarkResults.csv"),
                        help="Path to BenchmarkResults.csv")
    parser.add_argument("--summary", type=Path, default=Path("BenchmarkSummary.csv"),
                        help="Path to BenchmarkSummary.csv")
    parser.add_argument("--output-dir", type=Path, default=Path("Visualizations"),
                        help="Directory for derived CSV and PNG outputs")
    parser.add_argument("--bin-width-us", type=float, default=1_000.0,
                        help="Completion timeline window width in microseconds (default: 1000)")
    args = parser.parse_args()
    try:
        return run(args.results, args.summary, args.output_dir, args.bin_width_us)
    except (ValidationError, OSError, csv.Error) as exc:
        print(f"Visualizer validation failed: {exc}", file=sys.stderr)
        return 2

if __name__ == "__main__":
    raise SystemExit(main())
