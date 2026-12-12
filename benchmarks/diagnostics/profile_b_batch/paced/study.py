#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0
"""Collect or replay the two scheduled loads on the isolated Linux binaries."""
import csv
import hashlib
import json
from pathlib import Path
import platform
import random
import shutil
from statistics import median
import subprocess
import sys

ARMS = {"server": 0, "fixed": 0, "lazy": 64, "tight": 1}
CACHE_ARMS = {"fixed": 0, "lazy": 64, "cache1": 64, "cache2": 64}
DEPTH = {"cache1": 1, "cache2": 2}
CACHE_METRICS = ["slots", "workers", "hits", "returns", "retired", "positions", "stop_checked"]
ORDERS = [(0, 1, 3, 2), (1, 2, 0, 3), (2, 3, 1, 0), (3, 0, 2, 1)]
MODES = ["paced", "slow"]
BLOCKS = 24
METRICS = ["fast_p99_us", "slow_p99_us", "network_to_logic_p99_us",
           "logic_to_network_p99_us", "queue_oldest_age_max_us", "queue_depth_high_watermark",
           "send_lag_p99_us", "send_lag_max_us", "elapsed_us", "shutdown_us", "slow_max_outstanding"]
COUNTERS = ["peak", "acquired", "released", "denied", "failed", "live"]
SOCKETS = ["sends", "segments", "partial", "blocked", "retrans"]


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check(ok, label):
    if not ok:
        raise ValueError(label)


def read_run(raw, mode, arm, arms=ARMS):
    data = json.loads(raw.read_bytes())
    log = raw.with_suffix(".stderr")
    stats = json.loads(log.read_bytes())
    held = mode == "slow"
    required = dict(schema="gamenet.profile_b_paced.v1", status="ok", scenario=mode,
                    clients=4, io_threads=2, messages_per_client=4096, payload_bytes=256,
                    batch_messages=32, period_us=2000, target_messages_per_second=64000,
                    hold_us=160000 if held else 0, replies=16384, cross_domain_handoffs=32768,
                    queue_depth_at_stop=0)
    check(all(data[k] == v for k, v in required.items()), raw)
    for key in METRICS + ["slow_rcvbuf_bytes", "slow_port"]:
        if key.startswith("slow_") and not held:
            check(data[key] is None, raw)
        else:
            check(type(data[key]) is int and data[key] >= 0, raw)
    check(data["elapsed_us"] >= 254000 and data["send_lag_max_us"] >= data["send_lag_p99_us"], raw)
    check(all(type(stats[k]) is int and stats[k] >= 0 for k in COUNTERS), log)
    check(stats["limit"] == arms[arm] and stats["peak"] <= arms[arm], log)
    if arms == CACHE_ARMS:
        check(all(type(stats[k]) is int and stats[k] >= 0 for k in CACHE_METRICS), log)
        depth = DEPTH.get(arm, 0)
        check(stats["stop_checked"] == 1 and stats["positions"] == 0, log)
        check(stats["slots"] == depth and stats["denied"] == 0, log)
        if depth:
            check(stats["workers"] == 2 and stats["hits"] > 0, log)
            check(stats["returns"] == stats["hits"] + stats["acquired"], log)
            check(2 <= stats["retired"] <= min(2 * depth, stats["acquired"]), log)
        else:
            check(not any(stats[k] for k in ("hits", "returns", "retired", "workers")), log)
    check(stats["acquired"] == stats["released"] and stats["failed"] == stats["live"] == 0, log)
    if arm in ("server", "fixed"):
        check(not stats["acquired"] and not stats["denied"], log)
    else:
        check(stats["acquired"] > 0 and stats["peak"] > 0, log)
    if arm == "lazy":
        check(stats["denied"] == 0, log)
    sockets = stats["sockets"]
    check(len(sockets) == len({s["port"] for s in sockets}) == 4, log)
    for s in sockets:
        check(0 < s["port"] <= 65535 and s["bytes"] == 4096 * 260 and s["sndbuf"] == 65536, log)
        check(all(type(s[k]) is int and s[k] >= 0 for k in SOCKETS), log)
        check(s["segments"] > 0 and s["sends"] > 0, log)
    pressure = None
    if held:
        check(data["slow_max_outstanding"] > 32 and 0 < data["slow_rcvbuf_bytes"] <= 32768, raw)
        check(data["slow_p99_us"] >= 150000, raw)
        peer, = [s for s in sockets if s["port"] == data["slow_port"]]
        pressure = peer["partial"] + peer["blocked"]
        check(pressure > 0, f"no backpressure on held peer in {raw}")
    counters = COUNTERS + (CACHE_METRICS if arms == CACHE_ARMS else [])
    return dict(**{k: data[k] for k in METRICS}, **{k: stats[k] for k in counters},
                **{k: sum(s[k] for s in sockets) for k in SOCKETS}, slow_pressure=pressure,
                raw_sha256=sha(raw), log_sha256=sha(log))


def save(path, rows):
    with path.open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=rows[0], lineterminator="\n")
        w.writeheader()
        w.writerows(rows)


def run(out, binaries=None):
    if binaries:
        for scenario in MODES:
            (out / scenario).mkdir()
        if (binaries / "cache.json").is_file():
            shutil.copyfile(binaries / "cache.json", out / "cache.json")
        for name in ("build.json", "storage.json"):
            shutil.copyfile(binaries/name, out/name)
        (out/"kernel.txt").write_text(platform.release() + "\n")
    build = json.loads((out/"build.json").read_bytes())
    storage = json.loads((out/"storage.json").read_bytes())
    check(storage["routes"] == 10000 and storage["peak"] == 64 and
          storage["denied"] == 9936 and storage["end"] == 0, "storage")
    cached = set(build["binaries"]) == set(CACHE_ARMS)
    arms = CACHE_ARMS if cached else ARMS
    check(set(build["binaries"]) == set(arms), "unexpected variants")
    if cached:
        tests = json.loads((out/"cache.json").read_bytes())
        expected = [dict(slots=n, idle=2*n, bytes=2*n*storage["block_bytes"], peak=64, end=0)
                    for n in (1, 2)]
        check(tests == expected, "cache ownership or cap")
    samples = []
    for block in range(BLOCKS + 1):
        for scenario in (MODES if block % 2 else MODES[::-1]):
            sequence = ORDERS[(block - 1 + 2 * (scenario == "slow")) % 4] if block else range(4)
            for slot, index in enumerate(sequence, 1):
                arm = list(arms)[index]
                raw = out/scenario/f"{block:02d}-{slot}-{arm}.json"
                if binaries:
                    exe = binaries / arm
                    check(sha(exe) == build["binaries"][arm], exe)
                    with raw.open("xb") as stdout, raw.with_suffix(".stderr").open("xb") as stderr:
                        subprocess.run([exe, scenario], stdout=stdout, stderr=stderr, timeout=30, check=True)
                samples.append(dict(scenario=scenario, block=block, slot=slot, arm=arm,
                                    **read_run(raw, scenario, arm, arms)))
        if binaries:
            print("completed block", block, flush=True)
    save(out/"runs.csv", samples)
    summary, effects = [], []
    rng = random.Random(20261213)
    resamples = [[rng.randrange(BLOCKS) for _ in range(BLOCKS)] for _ in range(10000)]
    for mode in MODES:
        groups = {arm: [s for s in samples if s["scenario"] == mode and s["arm"] == arm and s["block"]]
                  for arm in arms}
        for arm, rows in groups.items():
            check(len(rows) == BLOCKS, arm)
            fields = METRICS + COUNTERS + SOCKETS + ["slow_pressure"]
            if cached:
                fields += CACHE_METRICS
            values = {k: median(s[k] for s in rows) if rows[0][k] is not None else None for k in fields}
            summary.append(dict(scenario=mode, arm=arm, n=len(rows), **values,
                                max_live=max(s["peak"] for s in rows),
                                quota_runs=sum(s["denied"] > 0 for s in rows),
                                pressure_runs=sum(bool(s["slow_pressure"]) for s in rows)))
            print(mode, arm, values["fast_p99_us"], values["logic_to_network_p99_us"],
                  values["sends"], values["segments"], values["denied"])
        comparisons = [("server", "lazy"), ("fixed", "lazy"), ("lazy", "tight")]
        if cached:
            comparisons = [("fixed", "lazy"), ("lazy", "cache1"), ("lazy", "cache2"),
                           ("fixed", "cache1"), ("fixed", "cache2"), ("cache1", "cache2")]
        for reference, arm in comparisons:
            for metric in METRICS + ["sends", "segments", "acquired"]:
                baseline = [r[metric] for r in groups[reference]]
                if any(b is None or b <= 0 for b in baseline):
                    continue
                ratios = [r[metric]/b for r, b in zip(groups[arm], baseline, strict=True)]
                boot = sorted(median(ratios[i] for i in sample) for sample in resamples)
                before = [a["slot"] < b["slot"] for a, b in zip(groups[arm], groups[reference])]
                check(sum(before) == BLOCKS // 2, "unbalanced order")
                effects.append(dict(scenario=mode, reference=reference, arm=arm, metric=metric,
                                    ratio=median(ratios), lo=boot[249], hi=boot[9749],
                                    lower=sum(v < 1 for v in ratios), higher=sum(v > 1 for v in ratios),
                                    first=median(r for r, early in zip(ratios, before) if early),
                                    last=median(r for r, early in zip(ratios, before) if not early)))
    save(out/"summary.csv", summary)
    save(out/"effects.csv", effects)


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3):
        raise SystemExit("study.py OUT [BINARIES]")
    run(*(Path(arg).resolve() for arg in sys.argv[1:]))
