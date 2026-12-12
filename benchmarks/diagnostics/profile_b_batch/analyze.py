#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0
"""Validate the raw logs offline. No kernel privileges or sockets required."""
import csv
import hashlib
import json
import random
import sys
from pathlib import Path
from statistics import median

ARMS = ("default", "server", "batch", "both")
METRICS = ("messages_per_second", "network_to_logic_p99_us", "logic_to_network_p99_us",
           "queue_oldest_age_max_us", "cross_domain_handoffs", "shutdown_us")
TRACE = ("sends", "segments", "unsent", "retrans", "first_gap_ms", "gap_ms", "long_gaps")


def schedule():
    # Each arm occupies each slot three times in each phase, excluding block 0.
    orders = ((0, 1, 3, 2), (1, 2, 0, 3), (2, 3, 1, 0), (3, 0, 2, 1))
    for phase in ("trace", "timing"):
        for block in range(13):
            order = orders[(block - 1 + 2 * (phase == "timing")) % 4] if block else range(4)
            for slot, index in enumerate(order, 1):
                yield phase, block, slot, ARMS[index]


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def require(ok, source):
    if not ok:
        raise ValueError(f"Invalid Profile B evidence in {source}")


def load_scenario(repo):
    sys.path.insert(0, str(repo / "tools"))
    from hot_path_cost_common import load_inventory
    inventory = repo / "benchmarks/hot_path_cost_inventory.json"
    spec = next(s for s in load_inventory(inventory)["scenarios"]
                if s["key"] == "network-logic.callback-mutex")
    require(spec["arguments"] == ["5000", "256", "4"], inventory)
    return spec


def gaps(log):
    columns = ["port", "client_sent", "received", "server_sent", "sends", "segments", "unsent", "retrans"]
    columns += [f"gap_{i}_ns" for i in range(1, 80)]
    with log.open(newline="") as stream:
        reader = csv.reader(stream)
        require(next(reader) == columns, log)
        rows = [[int(v) for v in row] for row in reader]
    require(len(rows) == 4 and all(len(r) == len(columns) and min(r) >= 0 for r in rows), log)
    require(len({r[0] for r in rows}) == 4, log)
    for r in rows:
        require(0 < r[0] <= 65535 and r[1:4] == [5000 * 260] * 3 and min(r[4:6]) > 0, log)
    return [r[8] for r in rows], [v for r in rows for v in r[9:]], {
        k: sum(r[i] for r in rows) for i, k in enumerate(columns[4:8], 4)
    }


def validate(raw, spec, phase):
    from hot_path_cost_common import validate_child
    data = validate_child(json.loads(raw.read_bytes()), spec, "linux", "epoll", "Release", raw.name)
    require(data["cross_domain_handoffs"] == 40000 and data["messages_per_second"] > 0, raw)
    log = raw.with_suffix(".stderr")
    values = {key: data[key] for key in METRICS}
    if phase == "trace":
        first, later, counters = gaps(log)
        values.update(counters, first_gap_ms=median(first) / 1e6, gap_ms=median(later) / 1e6,
                      long_gaps=sum(t >= 35_000_000 for t in later))
    else:
        require(log.stat().st_size == 0, log)
    return values


def save(path, rows):
    with path.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


def main(repo, out):
    spec = load_scenario(repo)
    runs = []
    pools = {a: [] for a in ARMS}
    for phase, block, slot, arm in schedule():
        raw = out / phase / f"{block:02d}-{slot}-{arm}.json"
        log = raw.with_suffix(".stderr")
        values = validate(raw, spec, phase)
        runs.append(dict(phase=phase, block=block, slot=slot, arm=arm, **values,
                         raw_sha256=digest(raw), stderr_sha256=digest(log)))
        if block and phase == "trace":
            pools[arm].extend(gaps(log)[1])
    save(out / "runs.csv", runs)

    # Arm medians describe runs. Pooled gaps are correlated within each connection.
    summary, effects = [], []
    rng = random.Random(20261213)
    resamples = [[rng.randrange(12) for _ in range(12)] for _ in range(10000)]
    for phase in ("trace", "timing"):
        by_arm = {arm: [r for r in runs if r["phase"] == phase and r["arm"] == arm and r["block"]]
                  for arm in ARMS}
        for arm, series in by_arm.items():
            fields = METRICS + TRACE if phase == "trace" else METRICS
            row = dict(phase=phase, arm=arm, runs=len(series))
            row.update({k: median(r[k] for r in series) for k in fields})
            if phase == "trace":
                later = pools[arm]
                require(len(later) == 3744, arm)
                row.update(later=len(later), pooled_gap_ms=median(later) / 1e6,
                           total_long_gaps=sum(v >= 35_000_000 for v in later))
            summary.append(row)
            print(*row.values())

        # Compare batching at each NODELAY setting, plus NODELAY alone.
        for ref, arm in (("default", "server"), ("default", "batch"), ("server", "both"), ("default", "both")):
            for key in METRICS + (("sends", "segments") if phase == "trace" else ()):
                baseline = [s[key] for s in by_arm[ref]]
                if min(baseline) <= 0:
                    continue
                ratios = [s[key] / b for s, b in zip(by_arm[arm], baseline, strict=True)]
                boot = sorted(median(ratios[i] for i in sample) for sample in resamples)
                effects.append(dict(phase=phase, reference=ref, arm=arm, metric=key,
                                    ratio=median(ratios), lo=boot[249], hi=boot[9749],
                                    higher=sum(v > 1 for v in ratios), lower=sum(v < 1 for v in ratios)))
    save(out / "summary.csv", summary)
    save(out / "effects.csv", effects)


if __name__ == "__main__":
    main(*(Path(arg).resolve() for arg in sys.argv[1:]))
