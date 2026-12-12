#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0
"""Analyze one runner at a time. A = lazy, B = cache1, all ratios are B/A.

The primary outcome is slow/fast_p99_us. Each observation is a run's
reported statistic. No packet samples are pooled. Pair zero is checked
for completeness and excluded. Summary columns are arm medians except
for n, max_live and the two run counts. Effects are medians of paired
ratios, including the order and session subsets. The balanced diagnostic
takes the median of 24 geometric means of adjacent opposite-order ratios.

The descriptive 95% interval uses 10,000 bootstrap medians, nearest ranks
250 and 9750. Resample six sessions with replacement, then independently
draw four intact reversal groups with replacement per selected session.
Reuse the same draws across outcomes. This measures within-runner variation.
"""
import csv
from math import isfinite, sqrt
import random
from statistics import median

SCENARIOS = ("slow", "paced")
ARMS = ("lazy", "cache1")
SESSIONS = 6
PAIRS = 8
OUTCOMES = ("fast_p99_us", "send_lag_p99_us", "acquired", "shutdown_us")
SUMMARY = OUTCOMES + (
    "slow_p99_us", "network_to_logic_p99_us", "logic_to_network_p99_us",
    "queue_oldest_age_max_us", "queue_depth_high_watermark", "send_lag_max_us",
    "elapsed_us", "slow_max_outstanding", "peak", "released", "denied", "failed",
    "live", "sends", "segments", "partial", "blocked", "retrans", "slow_pressure",
    "slots", "workers", "hits", "returns", "retired", "positions", "stop_checked",
)


def _group(samples):
    groups = {}
    for row in samples:
        key = row["scenario"], row["session"], row["pair"]
        slot = row["slot"]
        slots = groups.setdefault(key, {})
        if type(slot) is not int or slot not in (1, 2) or slot in slots:
            raise ValueError(f"invalid or duplicate slot {slot} in {key}")
        slots[slot] = row
    expected = {(mode, s, p) for mode in SCENARIOS
                for s in range(1, SESSIONS + 1) for p in range(PAIRS + 1)}
    if groups.keys() != expected:
        raise ValueError(f"missing or unexpected pairs: {expected ^ groups.keys()}")
    measured = {mode: [] for mode in SCENARIOS}
    for key in sorted(expected):
        mode, session, pair = key
        slots = groups[key]
        if len(slots) != 2 or {r["arm"] for r in slots.values()} != set(ARMS):
            raise ValueError(f"expected one run per arm in {key}")
        if not pair:
            continue
        if pair % 2 == 0 and slots[1]["arm"] == groups[mode, session, pair - 1][1]["arm"]:
            raise ValueError(f"missing order reversal in {key}")
        measured[mode].append({r["arm"]: r for r in slots.values()})
    return measured


def _pair(lazy, cache1):
    row = dict(scenario=lazy["scenario"], session=lazy["session"], pair=lazy["pair"],
               order="AB" if lazy["slot"] == 1 else "BA")
    for metric in OUTCOMES:
        a, b = lazy[metric], cache1[metric]
        if not (isfinite(a) and isfinite(b) and a > 0 and b >= 0):
            raise ValueError(f"invalid {metric} ratio in {row}")
        row["lazy_" + metric] = a
        row["cache1_" + metric] = b
        row[metric + "_ratio"] = b / a
    return row


def _summary(mode, arm, rows):
    values = {k: median(r[k] for r in rows) if rows[0][k] is not None else None
              for k in SUMMARY}
    return dict(scenario=mode, arm=arm, n=len(rows), **values,
                max_live=max(r["peak"] for r in rows),
                quota_runs=sum(r["denied"] > 0 for r in rows),
                pressure_runs=sum(bool(r["slow_pressure"]) for r in rows))


def _draw(rng):
    for _ in range(SESSIONS):
        start = rng.randrange(SESSIONS) * PAIRS
        for _ in range(PAIRS // 2):
            first = start + 2 * rng.randrange(PAIRS // 2)
            yield first
            yield first + 1


def _effect(mode, metric, pairs, draws):
    key = metric + "_ratio"
    ratios = [p[key] for p in pairs]
    boot = sorted(median(ratios[i] for i in draw) for draw in draws)
    sessions = {f"session_{s}": median(p[key] for p in pairs if p["session"] == s)
                for s in range(1, SESSIONS + 1)}
    return dict(scenario=mode, reference="lazy", arm="cache1", metric=metric,
                n=len(ratios), ratio=median(ratios), lo=boot[249], hi=boot[9749],
                lower=sum(r < 1 for r in ratios), higher=sum(r > 1 for r in ratios),
                ab=median(p[key] for p in pairs if p["order"] == "AB"),
                ba=median(p[key] for p in pairs if p["order"] == "BA"),
                balanced=median(sqrt(a * b) for a, b in zip(ratios[::2], ratios[1::2])),
                **sessions)


def analyze(samples, out):
    """Write three CSVs from the full set of runs validated by study.read_run."""
    measured = _group(samples)
    rng = random.Random(20261213)
    draws = [tuple(_draw(rng)) for _ in range(10000)]
    pairs, summary, effects = [], [], []
    for mode, groups in measured.items():
        rows = [_pair(g["lazy"], g["cache1"]) for g in groups]
        pairs.extend(rows)
        for arm in ARMS:
            summary.append(_summary(mode, arm, [g[arm] for g in groups]))
        effects.extend(_effect(mode, k, rows, draws) for k in OUTCOMES)
    for name, rows in (("pairs", pairs), ("summary", summary), ("effects", effects)):
        with (out / f"{name}.csv").open("w", encoding="utf-8", newline="") as f:
            writer = csv.DictWriter(f, fieldnames=rows[0], lineterminator="\n")
            writer.writeheader()
            writer.writerows(rows)
