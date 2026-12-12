#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Compare two replayed native queue runs, preserving runner and pair order."""

import argparse
import csv
import json
import math
from pathlib import Path
import random
from statistics import median
import sys


ARMS = ("baseline", "candidate")
PAIRS = 24
SHARED = ("proc_cpu_ns_per_rtt", "rtt_per_second", "p99_us", "p999_us")
METRICS = {
    "churn": (
        "slowest_retirement_us", "first_wave_us", "later_median_us",
        "wave1_us", "wave2_us", "wave3_us", "wave4_us", "slowest_recovery_ms",
        "owner_ns_per_echo", "workload_mib_s", "echo_mib_s", "p99_us", "p999_us",
        "server_shutdown_ms", "listener_shutdown_ms",
    ),
    "64": SHARED, "4096": SHARED,
}
HIGHER_IS_BETTER = {"workload_mib_s", "echo_mib_s", "rtt_per_second"}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check_metrics(kind, metrics):
    require(isinstance(metrics, dict), "missing metrics")
    for key in METRICS[kind]:
        value = metrics.get(key)
        require(type(value) in (int, float) and math.isfinite(value) and value > 0,
                f"expected a finite positive {kind}/{key}")
    require(metrics["p99_us"] <= metrics["p999_us"], "unordered latency percentiles")
    if kind == "churn":
        waves = [metrics[f"wave{i}_us"] for i in range(1, 5)]
        require(metrics["first_wave_us"] == waves[0]
                and metrics["later_median_us"] == median(waves[1:])
                and metrics["slowest_retirement_us"] == max(waves),
                "inconsistent retirement measurements")


def read_run(path, repeat):
    doc = json.loads(path.read_text(encoding="utf-8"))
    require(isinstance(doc, dict) and type(doc.get("repeat")) is int
            and doc["repeat"] == repeat, f"{path}: expected repeat {repeat}")
    rows = doc.get("trials")
    require(isinstance(rows, list) and len(rows) == 2 * (PAIRS + 1) * len(METRICS),
            f"{path}: incomplete trial inventory")
    groups = {kind: [] for kind in METRICS}
    for a, b in zip(rows[::2], rows[1::2]):
        require(isinstance(a, dict) and isinstance(b, dict), "invalid trial")
        kind, index = a.get("kind"), a.get("pair")
        require(kind in METRICS and kind == b.get("kind")
                and type(index) is int and type(b.get("pair")) is int
                and index == b["pair"] == len(groups[kind]) <= PAIRS,
                f"{path}: missing, duplicate or nonadjacent pair")
        require((a.get("arm"), b.get("arm")) in (ARMS, ARMS[::-1]), "invalid pair arms")
        for row in (a, b):
            check_metrics(kind, row.get("metrics"))
        groups[kind].append((a["arm"], {row["arm"]: row["metrics"] for row in (a, b)}))
    for kind, pairs in groups.items():
        require(len(pairs) == PAIRS + 1, f"{path}: incomplete {kind}")
        del pairs[0]  # One warm-up pair per workload.
        require(sum(first == "baseline" for first, _ in pairs) == PAIRS // 2,
                f"{path}: unbalanced {kind} order")
    return groups


def summarize(pairs, key):
    before, after = ([values[arm][key] for _, values in pairs] for arm in ARMS)
    changes = [100 * (b / a - 1) for a, b in zip(before, after)]
    # Match hub_close_compare.paired_interval. Resample whole pairs, never echoes.
    rng = random.Random(20261201)
    draws = sorted(median(rng.choices(changes, k=len(changes))) for _ in range(10000))
    higher = sum(b > a for a, b in zip(before, after))
    worse = sum(b < a for a, b in zip(before, after)) if key in HIGHER_IS_BETTER else higher
    stats = (median(before), median(after), median(changes), draws[249], draws[9749])
    return [len(pairs), *(f"{x:.6f}" for x in stats), higher, worse]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("summaries", nargs=2, type=Path, help="repeat 1 then 2")
    args = parser.parse_args()
    try:
        one, two = (read_run(path, i) for i, path in enumerate(args.summaries, 1))
        for kind in METRICS:
            require(all(a[0] != b[0] for a, b in zip(one[kind], two[kind])),
                    f"{kind}: second run did not reverse pair order")
    except (OSError, TypeError, ValueError, OverflowError) as error:
        parser.error(str(error))

    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(("kind", "group", "metric", "pairs", "baseline_median", "candidate_median",
                     "paired_change_pct", "ci95_low_pct", "ci95_high_pct", "increased", "worse"))
    for kind, metrics in METRICS.items():
        pooled = one[kind] + two[kind]
        groups = {"repeat_1": one[kind], "repeat_2": two[kind], "pooled": pooled}
        for arm in ARMS:
            groups[f"{arm}_first"] = [p for p in pooled if p[0] == arm]
        for key in metrics:
            for group, pairs in groups.items():
                writer.writerow([kind, group, key, *summarize(pairs, key)])


if __name__ == "__main__":
    main()
